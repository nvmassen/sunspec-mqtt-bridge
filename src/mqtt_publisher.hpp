#pragma once

// Publishes buffered readings to an MQTT broker at QoS 1, plus a retained
// "online"/"offline" status the consumers can trust.

#include <mqtt/async_client.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "buffer.hpp"

namespace bridge {

struct MqttConfig {
  std::string uri;  // e.g. tcp://localhost:1883
  std::string client_id;
  std::string topic;
  std::string status_topic;
  std::chrono::milliseconds timeout{5000};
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

  // Connects first if needed; throws mqtt::exception if that fails. Returns
  // the seqs the broker acknowledged, in order. Stops at the first record
  // that isn't acknowledged in time, so a dead connection costs one timeout
  // per batch, not one per record.
  std::vector<std::int64_t> publish(const std::vector<Record>& records);

 private:
  MqttConfig config_;
  mqtt::async_client client_;
};

// Publishes up to `batch` buffered records, newest first, and removes the
// ones the broker acknowledged; the rest wait for the next call. Returns how
// many were removed. Throws like MqttPublisher::publish().
std::size_t forward(Buffer& buffer, MqttPublisher& publisher, std::size_t batch);

}  // namespace bridge
