// The built executable, as a service manager runs it: flags, the signal
// path and the exit code are only exercised here.

#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "decode_batch.hpp"
#include "simulator.hpp"
#include "test_broker.hpp"

using namespace std::chrono_literals;

namespace {

pid_t start_bridge(std::vector<std::string> args) {
  args.insert(args.begin(), BRIDGE_PATH);
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (auto& a : args) {
    argv.push_back(a.data());
  }
  argv.push_back(nullptr);
  pid_t pid = 0;
  if (posix_spawn(&pid, BRIDGE_PATH, nullptr, nullptr, argv.data(), environ) != 0) {
    throw std::runtime_error("cannot start " + args.front());
  }
  return pid;
}

// The exit code, or -1 if it didn't exit normally within `timeout`; then it
// is killed, so a broken shutdown fails the test instead of hanging it.
int exit_code(pid_t pid, std::chrono::milliseconds timeout = 5s) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  int status = 0;
  for (;;) {
    const pid_t done = ::waitpid(pid, &status, WNOHANG);
    if (done == pid) {
      return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    if ((done == -1 && errno != EINTR) || std::chrono::steady_clock::now() > deadline) {
      ::kill(pid, SIGKILL);
      ::waitpid(pid, nullptr, 0);
      return -1;
    }
    std::this_thread::sleep_for(10ms);
  }
}

// The bridge's flags for a simulated inverter and a test broker.
std::vector<std::string> args_for(const bridge::sim::Simulator& inverter,
                                  const test::Broker& broker) {
  return {"--host",        "127.0.0.1", "--port",           std::to_string(inverter.port()),
          "--max-power-w", "5000",      "--mqtt",           broker.uri(),
          "--poll",        "1",         "--batch-interval", "1",
          "--buffer",      ":memory:"};
}

}  // namespace

TEST(BinaryTest, PublishesThenStopsCleanlyOnSigterm) {
  const bridge::sim::Simulator inverter;
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "sunspec/readings");

  const pid_t bridge = start_bridge(args_for(inverter, broker));
  const auto msg = consumer.next(10s);
  ::kill(bridge, SIGTERM);
  // Within one Modbus or MQTT timeout, never a poll or batch interval.
  const int code = exit_code(bridge);  // before any ASSERT, so the child never outlives the test

  EXPECT_EQ(code, 0);
  ASSERT_TRUE(msg);
  const auto batch = test::decode_batch(msg->to_string());
  ASSERT_GT(batch.readings_size(), 0);
  EXPECT_EQ(batch.readings(0).serial(), "SIM0001");
  EXPECT_EQ(batch.readings(0).sunspec_model(), 103U);
  EXPECT_DOUBLE_EQ(batch.readings(0).ac_power_w(), 2840.0);
}

// A bridge that dies can't say "offline" itself; the broker does, with its will.
TEST(BinaryTest, BrokerSaysOfflineWhenTheBridgeDies) {
  const bridge::sim::Simulator inverter;
  const test::Broker broker;
  test::Subscriber status(broker.uri(), "sunspec/status");

  const pid_t bridge = start_bridge(args_for(inverter, broker));
  const auto online = status.next(10s);
  ::kill(bridge, SIGKILL);
  exit_code(bridge);
  const auto offline = status.next();

  ASSERT_TRUE(online && offline);
  EXPECT_EQ(online->to_string(), "online");
  EXPECT_EQ(offline->to_string(), "offline");
}

// The TLS flags reach the connection: each file in its place, or the broker
// refuses the bridge.
TEST(BinaryTest, ConnectsOverTlsWithItsCertificate) {
  const bridge::sim::Simulator inverter;
  const test::Broker broker(test::Broker::Transport::Tls);
  test::Subscriber status(broker.uri(), "sunspec/status");

  auto args = args_for(inverter, broker);
  const std::string dir = TLS_DIR;
  args.insert(args.end(), {"--ca-file", dir + "/ca.pem", "--client-cert", dir + "/client.pem",
                           "--client-key", dir + "/client.key"});
  const pid_t bridge = start_bridge(args);
  const auto online = status.next(10s);
  ::kill(bridge, SIGTERM);
  const int code = exit_code(bridge);

  EXPECT_EQ(code, 0);
  ASSERT_TRUE(online);
  EXPECT_EQ(online->to_string(), "online");
}

TEST(BinaryTest, RefusesBadSettingsAtStartup) {
  EXPECT_NE(exit_code(start_bridge({"--host", "127.0.0.1"})), 0);  // --max-power-w missing
  const std::vector<std::vector<std::string>> bad{
      {"--buffer", "/nonexistent/dir/bridge.db"},
      {"--mqtt", "mqtts://127.0.0.1:8883"},  // a scheme that would get no TLS options
      {"--ca-file", TLS_DIR "/ca.pem"},      // with the default tcp:// broker: plain text
      {"--mqtt", "ssl://127.0.0.1:8883", "--client-cert", TLS_DIR "/client.pem"},  // no key
  };
  for (auto args : bad) {
    args.insert(args.begin(), {"--host", "127.0.0.1", "--max-power-w", "5000"});
    EXPECT_EQ(exit_code(start_bridge(args)), 1) << args[4];
  }
}
