// Both loops together, from a simulated inverter to a real broker, as main()
// runs them.

#include "bridge.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "payload.hpp"
#include "simulator.hpp"
#include "test_broker.hpp"

using namespace std::chrono_literals;

TEST(BridgeTest, ReadingsGoFromTheInverterToTheBroker) {
  const bridge::sim::Simulator inverter;
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "readings");

  bridge::ModbusClient client("127.0.0.1", inverter.port(), 1, 2s);
  bridge::ReadingGuard::Config limits;
  limits.max_power_w = 5000;
  bridge::ReadingGuard guard(limits);
  bridge::Buffer buffer(":memory:", 100);
  bridge::MqttPublisher publisher({broker.uri(), "bridge", "readings", "status", 5s});
  bridge::BoundedQueue<std::string> queue(10);
  bridge::Stop stop;

  std::thread reader([&] { bridge::read_loop(client, guard, 20ms, queue, stop); });
  std::thread sender([&] { bridge::publish_loop(queue, buffer, publisher, 200ms, 100); });
  const auto msg = consumer.next();
  // The order main() uses; a loop that ignores it hangs the test here.
  stop.request();
  reader.join();
  queue.close();
  sender.join();

  ASSERT_TRUE(msg);
  const auto batch = bridge::decode_batch(msg->to_string());
  ASSERT_GT(batch.readings_size(), 0);
  const auto& newest = batch.readings(0);
  EXPECT_EQ(newest.serial(), "SIM0001");
  EXPECT_EQ(newest.sunspec_model(), 103U);
  EXPECT_DOUBLE_EQ(newest.ac_power_w(), 2840.0);
}

// After a long outage the backlog can take minutes to send; a stop must not
// wait for it. Batches of one make a full drain thousands of round trips.
TEST(BridgeTest, ShutdownDoesNotWaitForTheBacklog) {
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "readings");
  bridge::Buffer buffer(":memory:", 5000);
  for (std::int64_t i = 0; i < 5000; ++i) {
    buffer.push(bridge::encode_reading("SIM0001", {}, std::chrono::system_clock::time_point{}));
  }
  bridge::MqttPublisher publisher({broker.uri(), "bridge", "readings", "status", 5s});
  bridge::BoundedQueue<std::string> queue(10);

  std::thread sender([&] { bridge::publish_loop(queue, buffer, publisher, 1ms, 1); });
  const bool started = consumer.next() != nullptr;  // draining has started
  queue.close();
  sender.join();  // before any ASSERT, which would leave it joinable
  ASSERT_TRUE(started);
  EXPECT_GT(buffer.size(), 4000U);
}

// New readings keep reaching the buffer while a backlog is sent; the queue
// alone holds only a few polls.
TEST(BridgeTest, BacklogDoesNotCrowdOutNewReadings) {
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "readings");
  bridge::Buffer buffer(":memory:", 5000);
  for (std::int64_t i = 0; i < 2000; ++i) {
    buffer.push(bridge::encode_reading("SIM0001", {}, std::chrono::system_clock::time_point{}));
  }
  bridge::MqttPublisher publisher({broker.uri(), "bridge", "readings", "status", 5s});
  bridge::BoundedQueue<std::string> queue(2);

  std::thread sender([&] { bridge::publish_loop(queue, buffer, publisher, 1ms, 1); });
  const bool started = consumer.next() != nullptr;
  int dropped = 0;
  for (int i = 0; i < 10; ++i) {
    dropped += queue.push("new") ? 0 : 1;
    std::this_thread::sleep_for(5ms);
  }
  queue.close();
  sender.join();
  ASSERT_TRUE(started);
  EXPECT_EQ(dropped, 0);
}

// Consumers tell a quiet bridge from a dead one by its status, also at
// night, when there is nothing to send.
TEST(BridgeTest, SaysOnlineWithNothingToSend) {
  const test::Broker broker;
  test::Subscriber status(broker.uri(), "status");
  bridge::Buffer buffer(":memory:", 10);
  bridge::MqttPublisher publisher({broker.uri(), "bridge", "readings", "status", 5s});
  bridge::BoundedQueue<std::string> queue(10);

  std::thread sender([&] { bridge::publish_loop(queue, buffer, publisher, 10ms, 10); });
  const auto msg = status.next();
  queue.close();
  sender.join();
  ASSERT_TRUE(msg);
  EXPECT_EQ(msg->to_string(), "online");
}
