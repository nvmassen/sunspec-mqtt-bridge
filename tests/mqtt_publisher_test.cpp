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
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// POSIX declares it nowhere; posix_spawn needs it to pass our environment on.
extern char** environ;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

using namespace std::chrono_literals;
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
  if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0 ||
      ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    throw std::runtime_error("free_port: no socket");
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  ::close(fd);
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

// A mosquitto process for one test; the destructor stops it and reaps it.
class Broker {
 public:
  Broker() : port_(free_port()) {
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
  }
  ~Broker() {
    ::kill(pid_, SIGTERM);
    ::waitpid(pid_, nullptr, 0);
  }
  Broker(const Broker&) = delete;
  Broker& operator=(const Broker&) = delete;
  Broker(Broker&&) = delete;
  Broker& operator=(Broker&&) = delete;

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
  mqtt::const_message_ptr next() { return client_.try_consume_message_for(5s); }

 private:
  mqtt::async_client client_;
};

std::string retained_status(const std::string& uri) {
  const auto msg = Subscriber(uri, "status").next();
  return msg ? msg->to_string() : "";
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
