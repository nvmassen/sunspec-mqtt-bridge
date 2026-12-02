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

}  // namespace

TEST(BinaryTest, PublishesThenStopsCleanlyOnSigterm) {
  const bridge::sim::Simulator inverter;
  const test::Broker broker;
  test::Subscriber consumer(broker.uri(), "sunspec/readings");

  const pid_t bridge = start_bridge(
      {"--host", "127.0.0.1", "--port", std::to_string(inverter.port()), "--max-power-w", "5000",
       "--mqtt", broker.uri(), "--poll", "1", "--batch-interval", "1", "--buffer", ":memory:"});
  const bool published = consumer.next(10s) != nullptr;
  ::kill(bridge, SIGTERM);
  // Within one Modbus or MQTT timeout, never a poll or batch interval.
  const int code = exit_code(bridge);  // before any ASSERT, so the child never outlives the test

  EXPECT_TRUE(published);
  EXPECT_EQ(code, 0);
}

TEST(BinaryTest, RefusesBadSettingsAtStartup) {
  EXPECT_NE(exit_code(start_bridge({"--host", "127.0.0.1"})), 0);  // --max-power-w missing
  EXPECT_EQ(exit_code(start_bridge({"--host", "127.0.0.1", "--max-power-w", "5000", "--buffer",
                                    "/nonexistent/dir/bridge.db"})),
            1);
}
