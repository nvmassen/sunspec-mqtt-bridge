#include "bridge.hpp"

#include <cstdint>
#include <iostream>

#include "payload.hpp"
#include "sunspec.hpp"

namespace bridge {

void Stop::request() {
  {
    const std::scoped_lock lock(mutex_);
    stop_ = true;
  }
  requested_.notify_all();
}

bool Stop::wait_for(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  return requested_.wait_for(lock, timeout, [this] { return stop_; });
}

namespace {

std::string read_serial(ModbusClient& client) {
  const auto marker = client.read_holding_registers(sunspec::kMarkerAddress, 2);
  if (!sunspec::is_marker(marker.at(0), marker.at(1))) {
    throw sunspec::DecodeError("no SunSpec marker at 40000");
  }
  const auto common =
      client.read_holding_registers(sunspec::kCommonAddress, sunspec::kCommonReadCount);
  return sunspec::decode_common(common).serial_number;
}

// Reads once and queues the reading if the guard accepts it. Clears `serial`
// after every failure: a replaced inverter may come back on the same
// address, and its readings must not carry the old serial.
void read_once(ModbusClient& client, ReadingGuard& guard, Reachability& device, std::string& serial,
               BoundedQueue<std::string>& out, Clock::time_point now) {
  try {
    if (serial.empty()) {
      serial = read_serial(client);
    }
    const auto raw =
        client.read_holding_registers(sunspec::kInverterAddress, sunspec::kInverterReadCount);
    device.on_success(now);
    const auto reading = sunspec::decode_inverter(raw);
    const auto verdict = guard.check(raw, reading, now);
    if (verdict != Verdict::Accept) {
      std::clog << "Modbus: reading rejected as "
                << (verdict == Verdict::Frozen ? "frozen" : "impossible") << '\n';
    } else if (!out.push(encode_reading(serial, reading, std::chrono::system_clock::now()))) {
      std::clog << "Queue: full, dropped the oldest reading\n";
    }
  } catch (const ExceptionResponse& e) {
    device.on_success(now);  // it answered, so it is reachable
    serial.clear();
    std::clog << "Modbus: " << e.what() << '\n';
  } catch (const ModbusError& e) {
    device.on_failure(now);
    serial.clear();
    std::clog << "Modbus: " << e.what() << '\n';
  } catch (const sunspec::DecodeError& e) {
    serial.clear();
    std::clog << "SunSpec: " << e.what() << '\n';
  }
}

// Without waiting: the queue holds only a few minutes of polls.
void take_queued(BoundedQueue<std::string>& in, Buffer& buffer) {
  while (auto reading = in.pop_for(std::chrono::milliseconds(0))) {
    buffer.push(*reading);
  }
}

}  // namespace

void read_loop(ModbusClient& client, ReadingGuard& guard, std::chrono::milliseconds poll,
               BoundedQueue<std::string>& out, Stop& stop) {
  Reachability device(Reachability::Config{});
  std::string serial;
  for (;;) {
    const auto now = Clock::now();
    if (device.should_attempt(now)) {
      read_once(client, guard, device, serial, out, now);
    }
    if (stop.wait_for(poll)) {
      return;
    }
  }
}

void publish_loop(BoundedQueue<std::string>& in, Buffer& buffer, MqttPublisher& publisher,
                  std::chrono::milliseconds interval, std::size_t batch) {
  // Offline after one failure: each failed send already waited out a timeout.
  Reachability broker(Reachability::Config{1, std::chrono::seconds(1), std::chrono::minutes(1)});
  auto send_at = Clock::now() + interval;
  std::uint64_t dropped = 0;  // as last logged
  for (;;) {
    const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(send_at - Clock::now());
    // A send needs the queue to stay empty until send_at, which it does: one
    // reading per poll, each taken in well under a second.
    if (auto reading = in.pop_for(wait)) {
      buffer.push(*reading);
      continue;
    }
    if (in.closed()) {
      // No last send: the file keeps what is buffered for the next run.
      take_queued(in, buffer);
      buffer.flush();
      return;
    }
    const auto now = Clock::now();
    send_at = now + interval;
    if (buffer.dropped() != dropped) {
      std::clog << "Buffer: full, dropped the oldest " << buffer.dropped() - dropped
                << " readings\n";
      dropped = buffer.dropped();
    }
    if (!broker.should_attempt(now)) {
      continue;
    }
    try {
      publisher.connect();  // so the status says "online" with nothing to send too
      // Until a batch comes back short (buffer empty, or not acknowledged) or
      // shutdown starts: a backlog can take minutes, and the file keeps it.
      std::size_t sent = forward(buffer, publisher, batch);
      while (sent != 0 && sent == batch && !in.closed()) {
        take_queued(in, buffer);
        sent = forward(buffer, publisher, batch);
      }
      if (sent == 0 && buffer.size() > 0) {
        broker.on_failure(now);
        std::clog << "MQTT: batch not acknowledged; " << buffer.size() << " readings buffered\n";
      } else {
        broker.on_success(now);
      }
    } catch (const mqtt::exception& e) {
      broker.on_failure(now);
      std::clog << "MQTT: " << e.what() << "; " << buffer.size() << " readings buffered\n";
    }
  }
}

}  // namespace bridge
