// The built executable, as a service manager runs it: flags, the signal
// path and the exit code are only exercised here.

#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>

#include <chrono>
#include <csignal>
#include <stdexcept>
#include <string>
#include <vector>

#include "simulator.hpp"
#include "test_broker.hpp"

using namespace std::chrono_literals;

namespace {

pid_t start_bridge(std::vector<std::string> args) {
  args.insert(args.begin(), BRIDGE_PATH);
  std::vector<char*> argv;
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

// The exit code, or -1 if it didn't exit normally.
int exit_code(pid_t pid) {
  int status = 0;
  ::waitpid(pid, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

}  // namespace

TEST(BinaryTest, PublishesThenStopsCleanlyOnSigterm) {
  const bridge::sim::Simulator inverter;
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "sunspec/readings");

  const pid_t bridge = start_bridge(
      {"--host", "127.0.0.1", "--port", std::to_string(inverter.port()), "--max-power-w", "5000",
       "--mqtt", broker.uri(), "--poll", "1", "--batch-interval", "1", "--buffer", ":memory:"});
  const bool published = consumer.next(10s) != nullptr;
  const auto stop_at = std::chrono::steady_clock::now();
  ::kill(bridge, SIGTERM);
  const int code = exit_code(bridge);  // before any ASSERT, so the child never outlives the test

  EXPECT_TRUE(published);
  EXPECT_EQ(code, 0);
  // A stop waits for at most one Modbus or MQTT timeout, never for the poll or batch interval.
  EXPECT_LT(std::chrono::steady_clock::now() - stop_at, 5s);
}

TEST(BinaryTest, RefusesBadSettingsAtStartup) {
  EXPECT_NE(exit_code(start_bridge({"--host", "127.0.0.1"})), 0);  // --max-power-w missing
  EXPECT_EQ(exit_code(start_bridge({"--host", "127.0.0.1", "--max-power-w", "5000", "--buffer",
                                    "/nonexistent/dir/bridge.db"})),
            1);
}
