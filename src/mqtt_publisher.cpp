#include "mqtt_publisher.hpp"

#include <exception>
#include <iostream>
#include <utility>

#include "payload.hpp"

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

void MqttPublisher::connect() {
  if (!client_.is_connected()) {
    auto options = mqtt::connect_options_builder()
                       .connect_timeout(config_.timeout)
                       // Paho notices a half-open connection only when a
                       // ping goes unanswered, within about two of these;
                       // until then each batch waits out its timeout.
                       .keep_alive_interval(std::chrono::seconds(20))
                       .will(mqtt::message(config_.status_topic, "offline", kQos, kRetained))
                       .finalize();
    if (config_.uri.rfind("ssl://", 0) == 0) {
      // Both checks: a certificate from a trusted CA, and one issued for the
      // host in the URI. Either alone lets another server pose as the broker.
      auto ssl = mqtt::ssl_options_builder().enable_server_cert_auth(true).verify(true);
      if (!config_.tls.ca_file.empty()) {
        ssl.trust_store(config_.tls.ca_file);
      }
      if (!config_.tls.cert_file.empty()) {
        ssl.key_store(config_.tls.cert_file).private_key(config_.tls.key_file);
      }
      options.set_ssl(ssl.finalize());
    }
    client_.connect(options)->wait();
    client_.publish(config_.status_topic, "online", kQos, kRetained)->wait_for(config_.timeout);
  }
}

bool MqttPublisher::publish(const std::string& payload) {
  connect();
  try {
    return client_.publish(config_.topic, payload, kQos, !kRetained)->wait_for(config_.timeout);
  } catch (const mqtt::exception& e) {
    std::clog << "MQTT: connection lost while publishing: " << e.what() << '\n';
    return false;
  }
}

std::size_t forward(Buffer& buffer, MqttPublisher& publisher, std::size_t batch) {
  const auto records = buffer.newest(batch);
  if (records.empty() ||
      !publisher.publish(encode_batch(records, std::chrono::system_clock::now()))) {
    return 0;
  }
  for (const auto& r : records) {
    buffer.remove(r.seq);
  }
  return records.size();
}

}  // namespace bridge
