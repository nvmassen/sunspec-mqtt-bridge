// The reader and publisher loops, each against the real thing on its side:
// a simulated inverter or a real broker. BinaryTest runs them together.

#include "bridge.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>

#include "payload.hpp"
#include "simulator.hpp"
#include "test_broker.hpp"

using namespace std::chrono_literals;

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
// alone holds only a few polls. Without that, 10 pushes overflow 4 places.
TEST(BridgeTest, BacklogDoesNotCrowdOutNewReadings) {
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "readings");
  bridge::Buffer buffer(":memory:", 5000);
  for (std::int64_t i = 0; i < 2000; ++i) {
    buffer.push(bridge::encode_reading("SIM0001", {}, std::chrono::system_clock::time_point{}));
  }
  bridge::MqttPublisher publisher({broker.uri(), "bridge", "readings", "status", 5s});
  bridge::BoundedQueue<std::string> queue(4);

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

// Readings in memory are lost on a crash, but not on a clean stop: the next
// run sends them. The broker is never reached, so they can only be buffered.
TEST(BridgeTest, StopWritesMemoryToTheFile) {
  const auto path = std::filesystem::temp_directory_path() /
                    ("bridge_stop_test_" + std::to_string(::getpid()) + ".db");
  std::filesystem::remove(path);
  {
    bridge::Buffer buffer(path.string(), 10, 10);
    bridge::MqttPublisher publisher({"tcp://127.0.0.1:1", "bridge", "readings", "status", 1s});
    bridge::BoundedQueue<std::string> queue(10);
    queue.push("1");
    queue.push("2");
    queue.close();
    bridge::publish_loop(queue, buffer, publisher, 1h, 10);
  }
  EXPECT_EQ(bridge::Buffer(path.string(), 10).size(), 2U);
  std::filesystem::remove(path);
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

// The guard rails' promise: a refused reading never reaches the queue. The
// simulator serves the same registers every time, so they turn frozen.
TEST(BridgeTest, RefusedReadingsAreNotQueued) {
  const bridge::sim::Simulator inverter;
  bridge::ModbusClient client("127.0.0.1", inverter.port(), 1, 2s);
  bridge::ReadingGuard::Config limits;
  limits.max_power_w = 5000;
  limits.max_gap = 250ms;  // generous: a poll under TSan can take a while
  limits.frozen_after = 500ms;
  limits.frozen_after_any_state = 600ms;
  bridge::ReadingGuard guard(limits);
  bridge::BoundedQueue<std::string> queue(1000);
  bridge::Stop stop;
  const auto drain = [&queue] {
    int n = 0;
    while (queue.pop_for(0ms)) {
      ++n;
    }
    return n;
  };

  std::thread reader([&] { bridge::read_loop(client, guard, 20ms, queue, stop); });
  std::this_thread::sleep_for(900ms);  // frozen by now
  const int before = drain();
  std::this_thread::sleep_for(400ms);
  const int after = drain();
  stop.request();
  reader.join();
  EXPECT_GT(before, 0);
  EXPECT_EQ(after, 0);
}
