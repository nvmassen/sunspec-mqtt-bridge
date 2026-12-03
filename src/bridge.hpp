#pragma once

// The bridge's two threads. The reader polls the inverter and never waits on
// the network to the broker; the publisher owns the Buffer and the MQTT
// connection. Only a BoundedQueue of serialized readings lies between them.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <string>

#include "bounded_queue.hpp"
#include "buffer.hpp"
#include "guard_rails.hpp"
#include "modbus_client.hpp"
#include "mqtt_publisher.hpp"

namespace bridge {

// Ends the reader's sleep between polls at once, not after up to a poll.
class Stop {
 public:
  void request();
  // True once requested; otherwise waits up to `timeout` for it.
  bool wait_for(std::chrono::milliseconds timeout);

 private:
  std::mutex mutex_;
  std::condition_variable requested_;
  bool stop_ = false;
};

// Every `poll`, reads the inverter block and queues what the guard accepts.
// Returns once `stop` is requested; Modbus and decode errors are logged and
// retried, with backoff while the device is offline.
void read_loop(ModbusClient& client, ReadingGuard& guard, std::chrono::milliseconds poll,
               BoundedQueue<std::string>& out, Stop& stop);

// Moves queued readings into the buffer and, every `interval`, forwards the
// buffer in batches of up to `batch`. Returns once `in` is closed and drained
// and the buffer flushed to its file.
// Throws what the Buffer throws.
void publish_loop(BoundedQueue<std::string>& in, Buffer& buffer, MqttPublisher& publisher,
                  std::chrono::milliseconds interval, std::size_t batch);

}  // namespace bridge
