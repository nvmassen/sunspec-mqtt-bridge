// The publisher against a real mosquitto on a free port: the brief asks for
// a real broker, and a fake can't show what the broker retains.

#include "mqtt_publisher.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// posix_spawn needs it to pass our environment on. glibc's <unistd.h>
// declares it; macOS's doesn't.
#ifdef __APPLE__
extern char** environ;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif

using namespace std::chrono_literals;
using bridge::Buffer;
using bridge::MqttConfig;
using bridge::MqttPublisher;

namespace {

// Asks the kernel for a free port. Another process could take it before the
// broker binds it; on a test machine that's rare enough.
std::uint16_t free_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof addr;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the socket API
  const bool ok = fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) == 0 &&
                  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0;
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (fd >= 0) {
    ::close(fd);
  }
  if (!ok) {
    throw std::runtime_error("free_port: no socket");
  }
  return ntohs(addr.sin_port);
}

bool accepts_connections(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return false;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API
  const bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0;
  ::close(fd);
  return ok;
}

// A mosquitto process for one test, on a port that stays the same across
// stop() and start(), as a restarted broker's would. Without persistence, so
// a restart also forgets retained messages and subscriptions.
class Broker {
 public:
  Broker() : port_(free_port()) { start(); }
  ~Broker() { stop(); }
  Broker(const Broker&) = delete;
  Broker& operator=(const Broker&) = delete;
  Broker(Broker&&) = delete;
  Broker& operator=(Broker&&) = delete;

  void start() {
    std::string port = std::to_string(port_);
    std::string program = MOSQUITTO_PATH;
    std::string flag = "-p";
    std::vector<char*> argv{program.data(), flag.data(), port.data(), nullptr};
    posix_spawn_file_actions_t quiet{};
    posix_spawn_file_actions_init(&quiet);
    posix_spawn_file_actions_addopen(&quiet, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    const int rc = posix_spawn(&pid_, MOSQUITTO_PATH, &quiet, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&quiet);
    if (rc != 0) {
      throw std::runtime_error("cannot start " + program);
    }
    for (int i = 0; i < 500 && !accepts_connections(port_); ++i) {
      std::this_thread::sleep_for(10ms);
    }
    // Clearer than the connect timeouts the tests would hit otherwise.
    if (!accepts_connections(port_)) {
      throw std::runtime_error(program + " did not start on port " + port);
    }
  }
  void stop() {
    if (pid_ != 0) {
      ::kill(pid_, SIGTERM);
      ::waitpid(pid_, nullptr, 0);
      pid_ = 0;
    }
  }

  [[nodiscard]] std::string uri() const { return "tcp://127.0.0.1:" + std::to_string(port_); }

 private:
  std::uint16_t port_;
  pid_t pid_{};
};

// Generous: sanitizer builds on a loaded CI machine are slow.
MqttConfig config(const std::string& uri) { return {uri, "bridge", "readings", "status", 5s}; }

// Subscribes from a separate client, as a consumer would.
class Subscriber {
 public:
  Subscriber(const std::string& uri, const std::string& topic)
      : client_(uri, "", mqtt::NO_PERSISTENCE) {
    client_.start_consuming();
    client_.connect()->wait();
    client_.subscribe(topic, 1)->wait();
  }
  ~Subscriber() { client_.disconnect()->wait(); }
  Subscriber(const Subscriber&) = delete;
  Subscriber& operator=(const Subscriber&) = delete;
  Subscriber(Subscriber&&) = delete;
  Subscriber& operator=(Subscriber&&) = delete;

  // Null if nothing arrives in time.
  mqtt::const_message_ptr next(std::chrono::milliseconds timeout = 5s) {
    return client_.try_consume_message_for(timeout);
  }

 private:
  mqtt::async_client client_;
};

std::string retained_status(const std::string& uri) {
  const auto msg = Subscriber(uri, "status").next();
  return msg ? msg->to_string() : "";
}

// Payloads of the next `n` messages, fewer if the rest doesn't arrive in time.
std::vector<std::string> receive(Subscriber& subscriber, std::size_t n) {
  std::vector<std::string> payloads;
  for (; n > 0; --n) {
    const auto msg = subscriber.next();
    if (!msg) {
      break;
    }
    payloads.push_back(msg->to_string());
  }
  return payloads;
}

// While the broker is down, forward() throws or forwards nothing, depending
// on whether Paho has noticed the dropped connection yet.
std::size_t forward_while_down(Buffer& buffer, MqttPublisher& publisher) {
  try {
    return forward(buffer, publisher, 10);
  } catch (const mqtt::exception&) {
    return 0;
  }
}

}  // namespace

TEST(MqttPublisherTest, DeliversEveryRecordInOrder) {
  const Broker broker;
  Subscriber readings(broker.uri(), "readings");
  MqttPublisher publisher(config(broker.uri()));

  EXPECT_EQ(publisher.publish({{7, "a"}, {8, "b"}}), (std::vector<std::int64_t>{7, 8}));
  for (const char* expected : {"a", "b"}) {
    const auto msg = readings.next();
    ASSERT_TRUE(msg);
    EXPECT_EQ(msg->to_string(), expected);
    // The subscriber asked for QoS 1, so less means the bridge sent less.
    EXPECT_EQ(msg->get_qos(), 1);
  }
}

TEST(MqttPublisherTest, RetainedStatusFollowsTheBridge) {
  const Broker broker;
  {
    MqttPublisher publisher(config(broker.uri()));
    publisher.publish({});
    EXPECT_EQ(retained_status(broker.uri()), "online");
  }
  EXPECT_EQ(retained_status(broker.uri()), "offline");
}

TEST(MqttPublisherTest, ThrowsWhileTheBrokerIsDown) {
  MqttPublisher publisher(config("tcp://127.0.0.1:" + std::to_string(free_port())));
  EXPECT_THROW(publisher.publish({{1, "a"}}), mqtt::exception);
}

// The brief's integration test: readings taken while the broker is down wait
// in the buffer, and reach the consumer once it is back, newest first.
TEST(BrokerOutageTest, ReadingsWaitInTheBufferAndArriveWhenTheBrokerIsBack) {
  const auto path = std::filesystem::temp_directory_path() /
                    ("outage_test_" + std::to_string(::getpid()) + ".db");
  std::filesystem::remove(path);
  Buffer buffer(path.string(), 100);
  Broker broker;
  MqttPublisher publisher(config(broker.uri()));
  buffer.push("before");
  EXPECT_EQ(forward(buffer, publisher, 10), 1U);

  broker.stop();
  for (const char* reading : {"1", "2", "3"}) {
    buffer.push(reading);
    EXPECT_EQ(forward_while_down(buffer, publisher), 0U);
  }
  EXPECT_EQ(buffer.size(), 3U);

  broker.start();
  Subscriber readings(broker.uri(), "readings");
  EXPECT_EQ(forward(buffer, publisher, 2), 2U);
  EXPECT_EQ(forward(buffer, publisher, 2), 1U);
  EXPECT_EQ(buffer.size(), 0U);
  EXPECT_EQ(receive(readings, 3), (std::vector<std::string>{"3", "2", "1"}));
  // The restarted broker forgot everything; the reconnect said "online" again.
  EXPECT_EQ(retained_status(broker.uri()), "online");
  std::filesystem::remove(path);
}

// A long outage at volume: the buffer overflows, keeps the newest readings,
// and drains them all in batches, each exactly once and newest first.
TEST(BrokerOutageTest, LongOutageKeepsTheNewestAndDeliversEachOnce) {
  constexpr int kReadings = 5000;
  constexpr std::size_t kKept = 1000;
  const auto path = std::filesystem::temp_directory_path() /
                    ("long_outage_test_" + std::to_string(::getpid()) + ".db");
  std::filesystem::remove(path);
  Buffer buffer(path.string(), kKept);
  for (int i = 1; i <= kReadings; ++i) {
    buffer.push(std::to_string(i));
  }
  EXPECT_EQ(buffer.dropped(), kReadings - kKept);

  const Broker broker;
  Subscriber readings(broker.uri(), "readings");
  MqttPublisher publisher(config(broker.uri()));
  // Bounded, so a forward() that stops removing fails instead of hanging.
  for (std::size_t batch = 0; batch < kKept / 100; ++batch) {
    EXPECT_EQ(forward(buffer, publisher, 100), 100U);
  }
  EXPECT_EQ(buffer.size(), 0U);
  std::vector<std::string> newest;
  for (int i = kReadings; i > kReadings - static_cast<int>(kKept); --i) {
    newest.push_back(std::to_string(i));
  }
  EXPECT_EQ(receive(readings, kKept), newest);
  EXPECT_FALSE(readings.next(100ms)) << "a reading arrived twice or was not dropped";
  std::filesystem::remove(path);
}
