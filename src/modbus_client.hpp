#pragma once

// Reads holding registers from one Modbus TCP device through libmodbus.

#include <modbus.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace bridge {

// The read failed: no connection, a timeout, or a reply that cannot be trusted.
class ModbusError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The device answered with a Modbus exception: it is reachable, but refused
// the request.
class ExceptionResponse : public ModbusError {
 public:
  explicit ExceptionResponse(int code)
      : ModbusError("modbus exception " + std::to_string(code)), code_(code) {}
  [[nodiscard]] int code() const noexcept { return code_; }

 private:
  int code_;
};

// Not thread-safe: owned by the reader thread.
class ModbusClient {
 public:
  ModbusClient(const std::string& host, std::uint16_t port, int unit_id,
               std::chrono::milliseconds timeout);

  // Connects on first use and after any failure.
  std::vector<std::uint16_t> read_holding_registers(int address, int count);
  [[nodiscard]] bool connected() const;

 private:
  struct Free {
    void operator()(modbus_t* ctx) const noexcept;
  };
  std::unique_ptr<modbus_t, Free> ctx_;
};

}  // namespace bridge
