// sunspec-mqtt-bridge: reads a SunSpec inverter over Modbus TCP and publishes
// its readings to MQTT. Settings come from flags only; see --help.

#include <pthread.h>
#include <unistd.h>

#include <CLI/CLI.hpp>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "bridge.hpp"

namespace {

// The publisher empties it between sends, which take at most a few timeouts;
// 100 polls is minutes of slack.
constexpr std::size_t kQueueCapacity = 100;

int run(int argc, const char* const* argv) {
  CLI::App app{"Reads a SunSpec inverter over Modbus TCP and publishes its readings to MQTT."};
  std::string host;
  std::uint16_t port = 1502;
  int unit = 1;
  int poll_s = 1;
  bridge::ReadingGuard::Config guard;
  std::vector<double> voltage;
  bridge::MqttConfig mqtt{
      "tcp://localhost:1883",
      "sunspec-bridge",
      "sunspec/readings",
      "sunspec/status",
  };
  int interval_s = 2;
  std::size_t batch = 100;
  std::string buffer_path = "bridge.db";
  std::size_t buffer_rows = 100000;
  // A day of readings at the default poll, about 12 MB: a broker outage of up
  // to a day costs no flash writes.
  std::size_t memory_rows = 86400;

  app.add_option("--host", host, "Inverter address")->required();
  app.add_option("--port", port, "Modbus TCP port")->capture_default_str();
  app.add_option("--unit", unit, "Modbus unit id")
      ->capture_default_str()
      ->check(CLI::Range(1, 247));
  // At most 30 s: the guard treats a gap of a minute between reads as an outage.
  app.add_option("--poll", poll_s, "Seconds between reads")
      ->capture_default_str()
      ->check(CLI::Range(1, 30));
  app.add_option("--max-power-w", guard.max_power_w, "Inverter nameplate AC power, W")
      ->required()
      ->check(CLI::Range(1.0, 1e6));
  app.add_option("--voltage", voltage, "Phase-to-neutral limits MIN MAX, V; unchecked if absent")
      ->expected(2);
  app.add_option("--mqtt", mqtt.uri, "Broker URI, tcp:// or ssl://")->capture_default_str();
  app.add_option("--client-cert", mqtt.tls.cert_file,
                 "Certificate to show an ssl:// broker; needs --client-key")
      ->check(CLI::ExistingFile);
  app.add_option("--client-key", mqtt.tls.key_file, "Private key for --client-cert")
      ->check(CLI::ExistingFile);
  app.add_option("--ca-file", mqtt.tls.ca_file,
                 "CA certificates for an ssl:// broker; default: the system's")
      ->check(CLI::ExistingFile);
  app.add_option("--client-id", mqtt.client_id, "MQTT client id")->capture_default_str();
  app.add_option("--topic", mqtt.topic, "Topic for reading batches")->capture_default_str();
  app.add_option("--status-topic", mqtt.status_topic,
                 "Topic for the retained online/offline status")
      ->capture_default_str();
  app.add_option("--batch-interval", interval_s, "Seconds between sends")
      ->capture_default_str()
      ->check(CLI::Range(1, 3600));
  app.add_option("--batch-size", batch, "Readings per message")
      ->capture_default_str()
      ->check(CLI::Range(1, 10000));
  app.add_option("--buffer", buffer_path, "SQLite file for unsent readings")->capture_default_str();
  app.add_option("--buffer-rows", buffer_rows, "Readings kept while the broker is unreachable")
      ->capture_default_str()
      ->check(CLI::PositiveNumber);
  app.add_option("--memory-rows", memory_rows,
                 "Unsent readings kept in memory before --buffer; lost on a crash")
      ->capture_default_str()
      ->check(CLI::Range(0, 1000000));
  CLI11_PARSE(app, argc, argv);
  // Paho takes other spellings too (mqtts://), but only ssl:// gets TLS
  // options here; anything else would fail at every send instead of now.
  const bool tls = mqtt.uri.rfind("ssl://", 0) == 0;
  if (!tls && mqtt.uri.rfind("tcp://", 0) != 0) {
    throw std::invalid_argument("--mqtt must start with tcp:// or ssl://");
  }
  // Each would otherwise be ignored without a word, and the bridge connect
  // in plain text or without the identity it was given.
  const auto& t = mqtt.tls;
  if (!tls && !(t.ca_file.empty() && t.cert_file.empty())) {
    throw std::invalid_argument("--ca-file and --client-cert need an ssl:// broker");
  }
  if (t.cert_file.empty() != t.key_file.empty()) {
    throw std::invalid_argument("--client-cert and --client-key go together");
  }
  if (voltage.size() == 2) {
    guard.voltage = bridge::VoltageLimits{voltage[0], voltage[1]};
  }

  // Blocked before any thread starts, so every thread inherits the mask and
  // only sigwait() below sees these signals.
  sigset_t shutdown{};
  sigemptyset(&shutdown);
  sigaddset(&shutdown, SIGINT);
  sigaddset(&shutdown, SIGTERM);
  // A peer that closes its socket must cause a write error, not end the process.
  if (pthread_sigmask(SIG_BLOCK, &shutdown, nullptr) != 0 ||
      std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
    throw std::runtime_error("cannot set up signal handling");
  }

  // Everything that can fail on bad settings is built here, before any
  // thread runs, so a mistake ends the program at once with its reason.
  bridge::ModbusClient client(host, port, unit, std::chrono::seconds(2));
  bridge::ReadingGuard reading_guard(guard);
  bridge::Buffer buffer(buffer_path, buffer_rows, memory_rows);
  bridge::MqttPublisher publisher(mqtt);
  bridge::BoundedQueue<std::string> queue(kQueueCapacity);
  bridge::Stop stop;

  std::atomic<bool> failed{false};
  // A thread that dies asks main to shut the other one down. kill(), not
  // raise(): raise() targets the calling thread, where the signal is blocked.
  const auto guarded = [&failed](auto loop) {
    return [&failed, loop] {
      try {
        loop();
      } catch (const std::exception& e) {
        std::clog << "Fatal: " << e.what() << '\n';
        failed = true;
        ::kill(::getpid(), SIGTERM);
      }
    };
  };
  std::thread reader(guarded([&] {
    bridge::read_loop(client, reading_guard, std::chrono::seconds(poll_s), queue, stop);
  }));
  std::thread sender;
  try {
    sender = std::thread(guarded([&] {
      bridge::publish_loop(queue, buffer, publisher, std::chrono::seconds(interval_s), batch);
    }));
  } catch (...) {
    // A joinable std::thread must not be destroyed: that ends the program.
    stop.request();
    reader.join();
    throw;
  }

  int signal = 0;
  sigwait(&shutdown, &signal);
  // The reader first, so nothing is pushed after close(); then the
  // publisher buffers what is still queued.
  stop.request();
  reader.join();
  queue.close();
  sender.join();
  return failed ? 1 : 0;
}

}  // namespace

// The arguments come from the C runtime, whose signature isn't ours to change.
int main(int argc, char** argv) {  // NOLINT(misc-const-correctness)
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    std::cerr << "sunspec-mqtt-bridge: " << e.what() << '\n';
    return 1;
  }
}
