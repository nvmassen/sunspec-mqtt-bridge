#pragma once

// Hands items from one thread to another; the only state the bridge's two
// threads share.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace bridge {

template <typename T>
class BoundedQueue {
 public:
  // Throws std::invalid_argument for capacity 0.
  explicit BoundedQueue(std::size_t capacity) : capacity_(capacity) {
    if (capacity == 0) {
      throw std::invalid_argument("BoundedQueue: capacity must be at least 1");
    }
  }

  // Never blocks, so the reader keeps its poll rhythm. When full, the oldest
  // item makes room, as in the Buffer. Returns false if one was dropped.
  bool push(T item) {
    bool room = true;
    {
      const std::scoped_lock lock(mutex_);
      if (items_.size() == capacity_) {
        items_.pop_front();
        room = false;
      }
      items_.push_back(std::move(item));
    }
    ready_.notify_one();
    return room;
  }

  // Waits up to `timeout`. nullopt on timeout, or at once when closed and empty.
  std::optional<T> pop_for(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    if (!ready_.wait_for(lock, timeout, [this] { return closed_ || !items_.empty(); }) ||
        items_.empty()) {
      return std::nullopt;
    }
    T item = std::move(items_.front());
    items_.pop_front();
    return item;
  }

  // Wakes every pop_for; items already queued can still be taken.
  void close() {
    {
      const std::scoped_lock lock(mutex_);
      closed_ = true;
    }
    ready_.notify_all();
  }

  [[nodiscard]] bool closed() const {
    const std::scoped_lock lock(mutex_);
    return closed_;
  }

 private:
  std::size_t capacity_;
  mutable std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<T> items_;
  bool closed_ = false;
};

}  // namespace bridge
