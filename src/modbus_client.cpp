#include "modbus_client.hpp"

#include <cerrno>

namespace bridge {

void ModbusClient::Free::operator()(modbus_t* ctx) const noexcept {
  modbus_close(ctx);
  modbus_free(ctx);
}

ModbusClient::ModbusClient(const std::string& host, std::uint16_t port, int unit_id,
                           std::chrono::milliseconds timeout)
    // The _pi variant resolves host names, e.g. a container name.
    : ctx_(modbus_new_tcp_pi(host.c_str(), std::to_string(port).c_str())) {
  if (!ctx_) {
    throw ModbusError("modbus_new_tcp_pi: " + std::string(modbus_strerror(errno)));
  }
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(timeout).count();
  // Bounds both connecting and each reply.
  modbus_set_response_timeout(ctx_.get(), static_cast<std::uint32_t>(us / 1'000'000),
                              static_cast<std::uint32_t>(us % 1'000'000));
  modbus_set_slave(ctx_.get(), unit_id);
}

std::vector<std::uint16_t> ModbusClient::read_holding_registers(int address, int count) {
  if (!connected() && modbus_connect(ctx_.get()) == -1) {
    throw ModbusError("connect: " + std::string(modbus_strerror(errno)));
  }
  std::vector<std::uint16_t> registers(static_cast<std::size_t>(count));
  if (modbus_read_registers(ctx_.get(), address, count, registers.data()) == count) {
    return registers;
  }
  const int err = errno;
  if (err >= EMBXILFUN && err <= EMBXGTAR) {
    // A complete, matching reply: the connection is still in step.
    throw ExceptionResponse(err - MODBUS_ENOBASE);
  }
  // After a timeout or a bad reply, a late reply may still arrive on this
  // connection and be taken as the answer to the next request. Starting over
  // on a new connection rules that out.
  modbus_close(ctx_.get());
  throw ModbusError(modbus_strerror(err));
}

bool ModbusClient::connected() const { return modbus_get_socket(ctx_.get()) != -1; }

}  // namespace bridge
