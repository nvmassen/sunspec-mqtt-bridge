#pragma once

// A real mosquitto, and a consumer of it, for the tests that publish.

#include <arpa/inet.h>
#include <fcntl.h>
#include <mqtt/async_client.h>
#include <netinet/in.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// posix_spawn needs it to pass our environment on. glibc's <unistd.h>
// declares it; macOS's doesn't.
#ifdef __APPLE__
extern char** environ;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif

namespace test {

using namespace std::chrono_literals;

inline sockaddr_in loopback(std::uint16_t port) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  return addr;
}

// Asks the kernel for a free port. Another process could take it before the
// broker binds it; on a test machine that's rare enough.
inline std::uint16_t free_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr = loopback(0);
  socklen_t len = sizeof addr;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the socket API
  const bool ok = fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) == 0 &&
                  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0;
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (fd >= 0) {
    ::close(fd);
  }
  if (!ok) {
    throw std::runtime_error("free_port: no socket");
  }
  return ntohs(addr.sin_port);
}

inline bool accepts_connections(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return false;
  }
  sockaddr_in addr = loopback(port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API
  const bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0;
  ::close(fd);
  return ok;
}

// A mosquitto process for one test, on a port that stays the same across
// stop() and start(), as a restarted broker's would. Without persistence, so
// a restart also forgets retained messages and subscriptions.
class Broker {
 public:
  // TlsForOtherHost: a certificate from the right CA, issued for another host.
  enum class Transport : std::uint8_t { Tcp, Tls, TlsForOtherHost };

  explicit Broker(Transport transport = Transport::Tcp) : port_(free_port()) {
    if (transport != Transport::Tcp) {
      const std::string cert = transport == Transport::Tls ? "server" : "other-host";
      // mosquitto takes TLS settings only from a file. Clients are known by
      // their certificate, signed by the same CA, not by a user name.
      config_ =
          std::filesystem::temp_directory_path() / ("broker_" + std::to_string(port_) + ".conf");
      std::ofstream(config_) << "listener " << port_ << " 127.0.0.1\n"
                             << "allow_anonymous true\n"
                             << "require_certificate true\n"
                             << "cafile " TLS_DIR "/ca.pem\n"
                             << "certfile " TLS_DIR "/" << cert << ".pem\n"
                             << "keyfile " TLS_DIR "/" << cert << ".key\n";
    }
    start();
  }
  ~Broker() {
    stop();
    if (!config_.empty()) {
      std::filesystem::remove(config_);
    }
  }
  Broker(const Broker&) = delete;
  Broker& operator=(const Broker&) = delete;
  Broker(Broker&&) = delete;
  Broker& operator=(Broker&&) = delete;

  void start() {
    const std::string port = std::to_string(port_);
    std::string program = MOSQUITTO_PATH;
    std::string flag = config_.empty() ? "-p" : "-c";
    std::string value = config_.empty() ? port : config_.string();
    std::vector<char*> argv{program.data(), flag.data(), value.data(), nullptr};
    posix_spawn_file_actions_t quiet{};
    posix_spawn_file_actions_init(&quiet);
    // Both, not only stderr: a mosquitto left behind by a crashed test would
    // otherwise hold ctest's output pipe open, and ctest would wait for it.
    posix_spawn_file_actions_addopen(&quiet, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&quiet, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    const int rc = posix_spawn(&pid_, MOSQUITTO_PATH, &quiet, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&quiet);
    if (rc != 0) {
      throw std::runtime_error("cannot start " + program);
    }
    for (int i = 0; i < 500 && !accepts_connections(port_); ++i) {
      std::this_thread::sleep_for(10ms);
    }
    // Clearer than the connect timeouts the tests would hit otherwise.
    if (!accepts_connections(port_)) {
      throw std::runtime_error(program + " did not start on port " + port);
    }
  }
  // The process stays, so connections stay open, but nothing is answered: a
  // broker behind a dead network link, as the bridge sees it.
  void pause() const { ::kill(pid_, SIGSTOP); }
  void resume() const { ::kill(pid_, SIGCONT); }

  void stop() {
    resume();  // a stopped process doesn't act on SIGTERM until it continues
    if (pid_ != 0) {
      ::kill(pid_, SIGTERM);
      ::waitpid(pid_, nullptr, 0);
      pid_ = 0;
    }
  }

  [[nodiscard]] std::string uri() const {
    return (config_.empty() ? "tcp://" : "ssl://") + std::string("127.0.0.1:") +
           std::to_string(port_);
  }

 private:
  std::uint16_t port_;
  std::filesystem::path config_;  // empty: plain TCP, on the command line
  pid_t pid_{};
};

// Subscribes from a separate client, as a consumer would. On a TLS broker
// it shows the test client certificate: the broker requires one.
class Subscriber {
 public:
  Subscriber(const std::string& uri, const std::string& topic)
      : client_(uri, "", mqtt::NO_PERSISTENCE) {
    auto options = mqtt::connect_options_builder();
    if (uri.rfind("ssl://", 0) == 0) {
      options.ssl(mqtt::ssl_options_builder()
                      .trust_store(TLS_DIR "/ca.pem")
                      .key_store(TLS_DIR "/client.pem")
                      .private_key(TLS_DIR "/client.key")
                      .finalize());
    }
    client_.start_consuming();
    client_.connect(options.finalize())->wait();
    client_.subscribe(topic, 1)->wait();
  }
  ~Subscriber() { client_.disconnect()->wait(); }
  Subscriber(const Subscriber&) = delete;
  Subscriber& operator=(const Subscriber&) = delete;
  Subscriber(Subscriber&&) = delete;
  Subscriber& operator=(Subscriber&&) = delete;

  // Null if nothing arrives in time.
  mqtt::const_message_ptr next(std::chrono::milliseconds timeout = 5s) {
    return client_.try_consume_message_for(timeout);
  }

 private:
  mqtt::async_client client_;
};

}  // namespace test
