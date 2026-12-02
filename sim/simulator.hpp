#pragma once

// A SunSpec inverter on Modbus TCP, for tests: serves a register image from
// 40000 onwards to one client at a time, on its own thread.

#include <modbus.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

namespace bridge::sim {

class Simulator {
 public:
  // Port 0 picks a free port; see port().
  explicit Simulator(std::uint16_t port = 0);
  // Stops the server thread and waits for it.
  ~Simulator();
  Simulator(const Simulator&) = delete;
  Simulator& operator=(const Simulator&) = delete;
  // run() holds `this`, so the object must stay where it is.
  Simulator(Simulator&&) = delete;
  Simulator& operator=(Simulator&&) = delete;

  [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
  // Holds back every reply, to simulate a slow or hanging device.
  void set_response_delay(std::chrono::milliseconds delay) { delay_ms_ = delay.count(); }

 private:
  struct FreeContext {
    void operator()(modbus_t* ctx) const noexcept;
  };
  struct FreeMapping {
    void operator()(modbus_mapping_t* m) const noexcept { modbus_mapping_free(m); }
  };
  // libmodbus returns the listening socket but leaves closing it to us.
  class Listener {
   public:
    explicit Listener(int fd) : fd_(fd) {}
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;
    Listener(Listener&&) = delete;
    Listener& operator=(Listener&&) = delete;
    [[nodiscard]] int fd() const noexcept { return fd_; }

   private:
    int fd_;
  };

  void run();
  void serve();

  std::unique_ptr<modbus_t, FreeContext> ctx_;
  std::unique_ptr<modbus_mapping_t, FreeMapping> registers_;
  Listener listener_;
  std::uint16_t port_;
  std::atomic<std::chrono::milliseconds::rep> delay_ms_{0};
  std::atomic<bool> stop_{false};
  std::thread thread_;  // started at the end of the constructor
};

}  // namespace bridge::sim
