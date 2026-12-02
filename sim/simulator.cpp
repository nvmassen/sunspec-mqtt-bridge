#include "simulator.hpp"

#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <stdexcept>
#include <string>

namespace bridge::sim {

namespace {

constexpr int kFirstAddress = 40000;
constexpr int kRegisterCount = 123;  // 40000..40122, through the end-of-models marker
constexpr int kTickMs = 50;          // how often the thread checks stop_

[[noreturn]] void fail(const std::string& what) {
  throw std::runtime_error(what + ": " + modbus_strerror(errno));
}

bool readable(int fd) {
  pollfd p{fd, POLLIN, 0};
  return ::poll(&p, 1, kTickMs) > 0;
}

int listen_on(modbus_t* ctx) {
  if (ctx == nullptr) {
    fail("modbus_new_tcp");
  }
  const int fd = modbus_tcp_listen(ctx, 1);
  if (fd == -1) {
    fail("modbus_tcp_listen");
  }
  return fd;
}

std::uint16_t bound_port(int fd) {
  sockaddr_in addr{};
  socklen_t len = sizeof addr;
  // The POSIX socket API takes every address type as a generic sockaddr*.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == -1) {
    fail("getsockname");
  }
  return ntohs(addr.sin_port);
}

std::uint16_t s16(int value) { return static_cast<std::uint16_t>(value); }

// SunSpec addresses as in README.md: marker, common model 1, inverter model 103.
void load_image(modbus_mapping_t& m) {
  auto at = [&m](int address) -> std::uint16_t& {
    // libmodbus exposes the registers as a C array.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    return m.tab_registers[address - kFirstAddress];
  };
  const auto put_string = [&at](int address, const std::string& s) {
    for (std::size_t i = 0; i < s.size(); ++i) {
      const unsigned byte = static_cast<unsigned char>(s[i]);
      auto& reg = at(address + static_cast<int>(i / 2));
      reg = static_cast<std::uint16_t>(i % 2 == 0 ? byte << 8U : reg | byte);
    }
  };

  at(40000) = 0x5375;  // "SunS"
  at(40001) = 0x6E53;
  at(40002) = 1;
  at(40003) = 65;
  put_string(40004, "Simulator");
  put_string(40020, "SIM-5000");
  put_string(40044, "1.0.0");
  put_string(40052, "SIM0001");
  at(40068) = 1;

  at(40069) = 103;
  at(40070) = 50;
  at(40071) = 1234;  // A
  at(40075) = s16(-2);
  at(40079) = 2301;  // PhVphA
  at(40082) = s16(-1);
  at(40083) = 2840;  // W
  at(40085) = 5001;  // Hz
  at(40086) = s16(-2);
  at(40094) = 50000;  // WH, low word
  at(40098) = 3805;   // DCV
  at(40099) = s16(-1);
  at(40100) = 2950;  // DCW
  at(40103) = 452;   // TmpSnk
  at(40106) = s16(-1);
  at(40107) = 4;  // MPPT

  at(40121) = 0xFFFF;  // end of models
}

}  // namespace

void Simulator::FreeContext::operator()(modbus_t* ctx) const noexcept {
  modbus_close(ctx);
  modbus_free(ctx);
}

Simulator::Listener::~Listener() { ::close(fd_); }

Simulator::Simulator(std::uint16_t port)
    : ctx_(modbus_new_tcp(nullptr, port)),  // nullptr: listen on all addresses
      registers_(modbus_mapping_new_start_address(0, 0, 0, 0, kFirstAddress, kRegisterCount, 0, 0)),
      listener_(listen_on(ctx_.get())),
      port_(bound_port(listener_.fd())) {
  if (!registers_) {
    fail("modbus_mapping_new_start_address");
  }
  load_image(*registers_);
  // Started last, once everything run() touches is ready.
  thread_ = std::thread(&Simulator::run, this);
}

Simulator::~Simulator() {
  stop_ = true;
  thread_.join();
}

void Simulator::run() {
  while (!stop_) {
    if (!readable(listener_.fd())) {
      continue;
    }
    const int client = ::accept(listener_.fd(), nullptr, nullptr);
    if (client == -1) {
      continue;
    }
    modbus_set_socket(ctx_.get(), client);
    serve();
    modbus_close(ctx_.get());  // closes the client connection
  }
}

void Simulator::serve() {
  std::array<std::uint8_t, MODBUS_TCP_MAX_ADU_LENGTH> query{};
  while (!stop_) {
    if (!readable(modbus_get_socket(ctx_.get()))) {
      continue;
    }
    const int length = modbus_receive(ctx_.get(), query.data());
    if (length == -1) {
      return;  // the client closed the connection
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms_.load()));
    if (length > 0 && modbus_reply(ctx_.get(), query.data(), length, registers_.get()) == -1) {
      return;
    }
  }
}

}  // namespace bridge::sim
