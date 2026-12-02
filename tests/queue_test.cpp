#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <thread>

#include "bounded_queue.hpp"

using namespace std::chrono_literals;
using bridge::BoundedQueue;

TEST(BoundedQueueTest, FullQueueDropsTheOldest) {
  BoundedQueue<int> q(2);
  EXPECT_TRUE(q.push(1));
  EXPECT_TRUE(q.push(2));
  EXPECT_FALSE(q.push(3));
  EXPECT_EQ(q.pop_for(0ms), 2);
  EXPECT_EQ(q.pop_for(0ms), 3);
  EXPECT_EQ(q.pop_for(0ms), std::nullopt);
  EXPECT_THROW(BoundedQueue<int>(0), std::invalid_argument);
}

// The shutdown path: close() must wake a consumer that is waiting, without
// losing what was queued before.
TEST(BoundedQueueTest, CloseWakesTheConsumerAfterItDrains) {
  BoundedQueue<int> q(4);
  std::optional<int> first;
  std::optional<int> after_close = 0;
  std::thread consumer([&] {
    first = q.pop_for(10s);
    after_close = q.pop_for(10s);
  });
  q.push(1);
  std::this_thread::sleep_for(50ms);  // so the consumer is waiting when close() comes
  q.close();
  const auto start = std::chrono::steady_clock::now();
  consumer.join();
  EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
  EXPECT_EQ(first, 1);
  EXPECT_EQ(after_close, std::nullopt);
  EXPECT_TRUE(q.closed());
}
