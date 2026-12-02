// The Modbus client against the simulator, over real TCP on localhost.

#include <gtest/gtest.h>

#include <chrono>
#include <csignal>
#include <optional>
#include <thread>

#include "modbus_client.hpp"
#include "simulator.hpp"
#include "sunspec.hpp"

using namespace std::chrono_literals;
namespace ss = bridge::sunspec;
using bridge::ModbusClient;
using bridge::sim::Simulator;

namespace {

class ModbusClientTest : public testing::Test {
 protected:
  // Writing to a connection the peer has closed raises SIGPIPE, which would
  // end the test process. The bridge ignores it the same way.
  static void SetUpTestSuite() { ASSERT_NE(std::signal(SIGPIPE, SIG_IGN), SIG_ERR); }
};

ModbusClient client_for(std::uint16_t port, std::chrono::milliseconds timeout = 1s) {
  return {"127.0.0.1", port, 1, timeout};
}

bool reads_marker(ModbusClient& client) {
  const auto r = client.read_holding_registers(ss::kMarkerAddress, 2);
  return ss::is_marker(r[0], r[1]);
}

}  // namespace

TEST_F(ModbusClientTest, ReadsAndDecodesTheSimulator) {
  Simulator sim;
  auto client = client_for(sim.port());
  EXPECT_TRUE(reads_marker(client));
  const auto common = client.read_holding_registers(ss::kCommonAddress, ss::kCommonReadCount);
  EXPECT_EQ(ss::decode_common(common).manufacturer, "Simulator");
  const auto inverter = client.read_holding_registers(ss::kInverterAddress, ss::kInverterReadCount);
  EXPECT_EQ(ss::decode_inverter(inverter).ac_power_w, 2840.0);
}

TEST_F(ModbusClientTest, ExceptionReplyKeepsTheConnection) {
  Simulator sim;
  auto client = client_for(sim.port());
  try {
    client.read_holding_registers(1, 1);
    FAIL() << "expected ExceptionResponse";
  } catch (const bridge::ExceptionResponse& e) {
    EXPECT_EQ(e.code(), MODBUS_EXCEPTION_ILLEGAL_DATA_ADDRESS);
  }
  EXPECT_TRUE(client.connected());
}

// If the client kept the connection after a timeout, the late reply to the
// first request would arrive as the answer to the second.
TEST_F(ModbusClientTest, LateReplyIsNotTakenAsTheNextAnswer) {
  Simulator sim;
  auto client = client_for(sim.port(), 100ms);
  sim.set_response_delay(300ms);

  const auto start = std::chrono::steady_clock::now();
  EXPECT_THROW(client.read_holding_registers(ss::kMarkerAddress, 2), bridge::ModbusError);
  EXPECT_LT(std::chrono::steady_clock::now() - start, 300ms);
  EXPECT_FALSE(client.connected());

  sim.set_response_delay(0ms);
  std::this_thread::sleep_for(400ms);  // the late reply has now been sent
  EXPECT_TRUE(reads_marker(client));
}

TEST_F(ModbusClientTest, ReconnectsAfterTheDeviceRestarts) {
  std::optional<Simulator> sim(std::in_place);
  const auto port = sim->port();
  auto client = client_for(port);
  EXPECT_TRUE(reads_marker(client));

  sim.reset();
  EXPECT_THROW(client.read_holding_registers(ss::kMarkerAddress, 2), bridge::ModbusError);

  sim.emplace(port);
  EXPECT_TRUE(reads_marker(client));
}
