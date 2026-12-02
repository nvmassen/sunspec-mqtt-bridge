#pragma once

// Publishes batches of buffered readings to an MQTT broker at QoS 1, plus a
// retained "online"/"offline" status the consumers can trust.

#include <mqtt/async_client.h>

#include <chrono>
#include <cstddef>
#include <string>

#include "buffer.hpp"

namespace bridge {

struct MqttConfig {
  std::string uri;  // e.g. tcp://localhost:1883
  std::string client_id;
  std::string topic;
  std::string status_topic;
  std::chrono::milliseconds timeout{5000};
  // CA certificates that may sign an ssl:// broker's certificate; empty
  // means the system's. The {} keeps GCC's -Wmissing-field-initializers
  // quiet where an aggregate initialization leaves this out.
  std::string ca_file{};  // NOLINT(readability-redundant-member-init)
};

// Not thread-safe: owned by the publisher thread, like the Buffer. Registers
// no Paho callbacks, so nothing runs on Paho's threads.
class MqttPublisher {
 public:
  // Doesn't connect yet: the bridge must start, and buffer, while the broker
  // is down.
  explicit MqttPublisher(MqttConfig config);
  ~MqttPublisher();
  MqttPublisher(const MqttPublisher&) = delete;
  MqttPublisher& operator=(const MqttPublisher&) = delete;
  MqttPublisher(MqttPublisher&&) = delete;
  MqttPublisher& operator=(MqttPublisher&&) = delete;

  // Connects, and says "online", unless connected; throws mqtt::exception
  // if that fails.
  void connect();
  // Connects first if needed, like connect(). True
  // once the broker acknowledged the message, false if it didn't in time or
  // the connection dropped; the next call reconnects.
  bool publish(const std::string& payload);

 private:
  MqttConfig config_;
  mqtt::async_client client_;
};

// Sends up to `batch` buffered readings, newest first, as one message, and
// removes them once the broker acknowledged it. Returns how many were
// removed: 0 when the buffer is empty or the broker didn't acknowledge.
// Throws like MqttPublisher::publish().
std::size_t forward(Buffer& buffer, MqttPublisher& publisher, std::size_t batch);

}  // namespace bridge
