#include "mqtt_publisher.hpp"

#include <exception>
#include <iostream>
#include <utility>

namespace bridge {
namespace {

constexpr int kQos = 1;
constexpr bool kRetained = true;

}  // namespace

// No persistence and no sending while disconnected: the SQLite buffer is the
// only store, so a reading can't sit in two places and go out twice.
MqttPublisher::MqttPublisher(MqttConfig config)
    : config_(std::move(config)), client_(config_.uri, config_.client_id, mqtt::NO_PERSISTENCE) {}

MqttPublisher::~MqttPublisher() {
  try {
    if (client_.is_connected()) {
      // A clean DISCONNECT suppresses the will, so say "offline" ourselves.
      client_.publish(config_.status_topic, "offline", kQos, kRetained)->wait_for(config_.timeout);
      client_.disconnect()->wait_for(config_.timeout);
    }
  } catch (const std::exception& e) {
    // Nothing may leave a destructor. The status still ends up "offline": if
    // no DISCONNECT went out, the broker publishes the will.
    std::clog << "MQTT: clean shutdown failed: " << e.what() << '\n';
  }
}

std::vector<std::int64_t> MqttPublisher::publish(const std::vector<Record>& records) {
  if (!client_.is_connected()) {
    const auto options = mqtt::connect_options_builder()
                             .connect_timeout(config_.timeout)
                             // Paho notices a half-open connection only when a
                             // ping goes unanswered, within about two of these;
                             // until then each batch waits out its timeout.
                             .keep_alive_interval(std::chrono::seconds(20))
                             .will(mqtt::message(config_.status_topic, "offline", kQos, kRetained))
                             .finalize();
    client_.connect(options)->wait();
    client_.publish(config_.status_topic, "online", kQos, kRetained)->wait_for(config_.timeout);
  }

  // All sent before waiting on any: one round trip per batch, not per record.
  std::vector<mqtt::delivery_token_ptr> tokens;
  tokens.reserve(records.size());
  for (const auto& r : records) {
    tokens.push_back(client_.publish(config_.topic, r.payload, kQos, !kRetained));
  }

  std::vector<std::int64_t> acknowledged;
  try {
    for (std::size_t i = 0; i < tokens.size() && tokens[i]->wait_for(config_.timeout); ++i) {
      acknowledged.push_back(records[i].seq);
    }
  } catch (const mqtt::exception& e) {
    // Keep what was acknowledged; the next call reconnects, and throws if the
    // broker is really gone.
    std::clog << "MQTT: connection lost mid-batch: " << e.what() << '\n';
  }
  return acknowledged;
}

std::size_t forward(Buffer& buffer, MqttPublisher& publisher, std::size_t batch) {
  const auto acknowledged = publisher.publish(buffer.newest(batch));
  for (const auto seq : acknowledged) {
    buffer.remove(seq);
  }
  return acknowledged.size();
}

}  // namespace bridge
