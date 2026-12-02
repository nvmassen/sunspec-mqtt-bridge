// The publisher against a real mosquitto on a free port. A fake broker can't
// show what a real one retains or delivers.

#include "mqtt_publisher.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "decode_batch.hpp"
#include "payload.hpp"
#include "test_broker.hpp"

using namespace std::chrono_literals;
using bridge::Buffer;
using bridge::encode_reading;
using bridge::MqttConfig;
using bridge::MqttPublisher;
using test::Broker;
using test::decode_batch;
using test::free_port;
using test::Subscriber;

namespace {

// Generous: sanitizer builds on a loaded CI machine are slow.
MqttConfig config(const std::string& uri, std::chrono::milliseconds timeout = 5s) {
  return {uri, "bridge", "readings", "status", timeout};
}

std::string retained_status(const std::string& uri) {
  const auto msg = Subscriber(uri, "status").next();
  return msg ? msg->to_string() : "";
}

// A buffered reading, told apart by its read time.
std::string reading(std::int64_t time_ms) {
  return encode_reading("7E1234", {},
                        std::chrono::system_clock::time_point{std::chrono::milliseconds(time_ms)});
}

// The read times in the next `batches` messages, in the order they arrived.
std::vector<std::int64_t> received_times(Subscriber& subscriber, std::size_t batches) {
  std::vector<std::int64_t> times;
  for (; batches > 0; --batches) {
    const auto msg = subscriber.next();
    if (!msg) {
      break;
    }
    const auto batch = decode_batch(msg->to_string());
    for (const auto& r : batch.readings()) {
      EXPECT_EQ(r.serial(), "7E1234");
      times.push_back(r.time_ms());
    }
  }
  return times;
}

// While the broker is down, forward() throws or forwards nothing, depending
// on whether Paho has noticed the dropped connection yet.
std::size_t forward_while_down(Buffer& buffer, MqttPublisher& publisher) {
  try {
    return forward(buffer, publisher, 10);
  } catch (const mqtt::exception&) {
    return 0;
  }
}

class TempFile {
 public:
  explicit TempFile(const std::string& name)
      : path_(std::filesystem::temp_directory_path() /
              (name + "_" + std::to_string(::getpid()) + ".db")) {
    std::filesystem::remove(path_);  // a crashed earlier run may have left it
  }
  ~TempFile() { std::filesystem::remove(path_); }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(TempFile&&) = delete;
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

}  // namespace

TEST(MqttPublisherTest, DeliversBytesIntactAtQos1) {
  const Broker broker;
  Subscriber readings(broker.uri(), "readings");
  MqttPublisher publisher(config(broker.uri()));

  const std::string bytes("\x28\x00\xb5\x2f", 4);  // a NUL, as zstd output may hold
  EXPECT_TRUE(publisher.publish(bytes));
  const auto msg = readings.next();
  ASSERT_TRUE(msg);
  EXPECT_EQ(msg->to_string(), bytes);
  // The subscriber asked for QoS 1, so less means the bridge sent less.
  EXPECT_EQ(msg->get_qos(), 1);
}

TEST(MqttPublisherTest, RetainedStatusFollowsTheBridge) {
  const Broker broker;
  {
    MqttPublisher publisher(config(broker.uri()));
    EXPECT_TRUE(publisher.publish("x"));
    EXPECT_EQ(retained_status(broker.uri()), "online");
  }
  EXPECT_EQ(retained_status(broker.uri()), "offline");
}

TEST(MqttPublisherTest, ThrowsWhileTheBrokerIsDown) {
  // Short: nothing listens, so the whole timeout is waiting for nothing.
  MqttPublisher publisher(config("tcp://127.0.0.1:" + std::to_string(free_port()), 1s));
  EXPECT_THROW(publisher.publish("x"), mqtt::exception);
}

// Readings taken while the broker is down wait in the buffer and arrive,
// newest first, once it is back.
TEST(BrokerOutageTest, ReadingsWaitInTheBufferAndArriveWhenTheBrokerIsBack) {
  const TempFile file("outage_test");
  Buffer buffer(file.path(), 100);
  Broker broker;
  MqttPublisher publisher(config(broker.uri()));
  buffer.push(reading(0));
  EXPECT_EQ(forward(buffer, publisher, 10), 1U);

  broker.stop();
  for (const std::int64_t t : {1, 2, 3}) {
    buffer.push(reading(t));
    EXPECT_EQ(forward_while_down(buffer, publisher), 0U);
  }
  EXPECT_EQ(buffer.size(), 3U);

  broker.start();
  Subscriber readings(broker.uri(), "readings");
  EXPECT_EQ(forward(buffer, publisher, 10), 3U);
  EXPECT_EQ(buffer.size(), 0U);
  EXPECT_EQ(received_times(readings, 1), (std::vector<std::int64_t>{3, 2, 1}));
  // The restarted broker forgot everything; the reconnect said "online" again.
  EXPECT_EQ(retained_status(broker.uri()), "online");
}

// A batch the broker never acknowledged must stay buffered, even though the
// connection still looks up and nothing threw.
TEST(BrokerOutageTest, UnacknowledgedBatchStaysBuffered) {
  const TempFile file("unacknowledged_test");
  Buffer buffer(file.path(), 100);
  const Broker broker;
  MqttPublisher publisher(config(broker.uri(), 1s));
  buffer.push(reading(1));
  EXPECT_EQ(forward(buffer, publisher, 10), 1U);

  broker.pause();
  buffer.push(reading(2));
  EXPECT_EQ(forward(buffer, publisher, 10), 0U);
  EXPECT_EQ(buffer.size(), 1U);
  broker.resume();
}

// A long outage at volume: the buffer overflows, keeps the newest readings,
// and drains them all in batches, each exactly once and newest first.
TEST(BrokerOutageTest, LongOutageKeepsTheNewestAndDeliversEachOnce) {
  constexpr std::int64_t kReadings = 2000;
  constexpr std::size_t kKept = 500;
  constexpr std::size_t kBatch = 100;
  const TempFile file("long_outage_test");
  Buffer buffer(file.path(), kKept);
  for (std::int64_t t = 1; t <= kReadings; ++t) {
    buffer.push(reading(t));
  }
  EXPECT_EQ(buffer.dropped(), kReadings - kKept);

  const Broker broker;
  Subscriber readings(broker.uri(), "readings");
  MqttPublisher publisher(config(broker.uri()));
  // Bounded, so a forward() that stops removing fails instead of hanging.
  for (std::size_t i = 0; i < kKept / kBatch; ++i) {
    EXPECT_EQ(forward(buffer, publisher, kBatch), kBatch);
  }
  EXPECT_EQ(forward(buffer, publisher, kBatch), 0U);
  std::vector<std::int64_t> newest;
  for (std::int64_t t = kReadings; t > kReadings - static_cast<std::int64_t>(kKept); --t) {
    newest.push_back(t);
  }
  EXPECT_EQ(received_times(readings, kKept / kBatch), newest);
  EXPECT_FALSE(readings.next(100ms)) << "a batch arrived twice";
}

// Both sides prove who they are with certificates from the test CA.
TEST(MqttTlsTest, PublishesOverTls) {
  const Broker broker(Broker::Transport::Tls);
  auto tls = config(broker.uri());
  tls.tls = {TLS_DIR "/ca.pem", TLS_DIR "/client.pem", TLS_DIR "/client.key"};
  MqttPublisher publisher(tls);
  EXPECT_TRUE(publisher.publish("over TLS"));
}

// The broker's side: a client that can't prove who it is gets no connection.
TEST(MqttTlsTest, BrokerRefusesAClientWithoutACertificate) {
  const Broker broker(Broker::Transport::Tls);
  auto tls = config(broker.uri(), 1s);
  tls.tls.ca_file = TLS_DIR "/ca.pem";
  MqttPublisher publisher(tls);
  EXPECT_THROW(publisher.publish("must not leave"), mqtt::exception);
}

// What TLS is for: a server that can't prove it is the broker gets nothing.
TEST(MqttTlsTest, RefusesABrokerItCannotVerify) {
  const Broker broker(Broker::Transport::Tls);
  auto tls = config(broker.uri(), 1s);
  tls.tls = {TLS_DIR "/other-ca.pem", TLS_DIR "/client.pem", TLS_DIR "/client.key"};
  MqttPublisher publisher(tls);
  EXPECT_THROW(publisher.publish("must not leave"), mqtt::exception);
}

// A trusted CA isn't enough: the certificate must be for the host connected to.
TEST(MqttTlsTest, RefusesACertificateForAnotherHost) {
  const Broker broker(Broker::Transport::TlsForOtherHost);
  auto tls = config(broker.uri(), 1s);
  tls.tls = {TLS_DIR "/ca.pem", TLS_DIR "/client.pem", TLS_DIR "/client.key"};
  MqttPublisher publisher(tls);
  EXPECT_THROW(publisher.publish("must not leave"), mqtt::exception);
}
