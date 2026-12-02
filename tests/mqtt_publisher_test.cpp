// The publisher against a real mosquitto on a free port. A fake broker can't
// show what a real one retains or delivers.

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

#include "payload.hpp"

// posix_spawn needs it to pass our environment on. glibc's <unistd.h>
// declares it; macOS's doesn't.
#ifdef __APPLE__
extern char** environ;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif

using namespace std::chrono_literals;
using bridge::Buffer;
using bridge::decode_batch;
using bridge::encode_reading;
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
  // The process stays, so connections stay open, but nothing is answered: a
  // broker behind a dead network link, as the bridge sees it.
  void pause() const { ::kill(pid_, SIGSTOP); }
  void resume() const { ::kill(pid_, SIGCONT); }

  void stop() {
    resume();  // a stopped process doesn't act on SIGTERM until it continues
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
MqttConfig config(const std::string& uri, std::chrono::milliseconds timeout = 5s) {
  return {uri, "bridge", "readings", "status", timeout};
}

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

// A buffered reading, told apart by its read time.
std::string reading(std::int64_t time_ms) {
  return encode_reading("7E1234", {},
                        std::chrono::system_clock::time_point{std::chrono::milliseconds(time_ms)});
}

// The read times in the next `batches` messages, in the order they arrived.
std::vector<std::int64_t> received_times(Subscriber& subscriber, std::size_t batches) {
  std::vector<std::int64_t> times;
  for (; batches > 0; --batches) {
    const auto msg = subscriber.next();
    if (!msg) {
      break;
    }
    const auto batch = decode_batch(msg->to_string());
    for (const auto& r : batch.readings()) {
      EXPECT_EQ(r.serial(), "7E1234");
      times.push_back(r.time_ms());
    }
  }
  return times;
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

class TempFile {
 public:
  explicit TempFile(const std::string& name)
      : path_(std::filesystem::temp_directory_path() /
              (name + "_" + std::to_string(::getpid()) + ".db")) {
    std::filesystem::remove(path_);  // a crashed earlier run may have left it
  }
  ~TempFile() { std::filesystem::remove(path_); }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(TempFile&&) = delete;
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

}  // namespace

TEST(MqttPublisherTest, DeliversBytesIntactAtQos1) {
  const Broker broker;
  Subscriber readings(broker.uri(), "readings");
  MqttPublisher publisher(config(broker.uri()));

  const std::string bytes("\x28\x00\xb5\x2f", 4);  // a NUL, as zstd output may hold
  EXPECT_TRUE(publisher.publish(bytes));
  const auto msg = readings.next();
  ASSERT_TRUE(msg);
  EXPECT_EQ(msg->to_string(), bytes);
  // The subscriber asked for QoS 1, so less means the bridge sent less.
  EXPECT_EQ(msg->get_qos(), 1);
}

TEST(MqttPublisherTest, RetainedStatusFollowsTheBridge) {
  const Broker broker;
  {
    MqttPublisher publisher(config(broker.uri()));
    EXPECT_TRUE(publisher.publish("x"));
    EXPECT_EQ(retained_status(broker.uri()), "online");
  }
  EXPECT_EQ(retained_status(broker.uri()), "offline");
}

TEST(MqttPublisherTest, ThrowsWhileTheBrokerIsDown) {
  // Short: nothing listens, so the whole timeout is waiting for nothing.
  MqttPublisher publisher(config("tcp://127.0.0.1:" + std::to_string(free_port()), 1s));
  EXPECT_THROW(publisher.publish("x"), mqtt::exception);
}

// Readings taken while the broker is down wait in the buffer and arrive,
// newest first, once it is back.
TEST(BrokerOutageTest, ReadingsWaitInTheBufferAndArriveWhenTheBrokerIsBack) {
  const TempFile file("outage_test");
  Buffer buffer(file.path(), 100);
  Broker broker;
  MqttPublisher publisher(config(broker.uri()));
  buffer.push(reading(0));
  EXPECT_EQ(forward(buffer, publisher, 10), 1U);

  broker.stop();
  for (const std::int64_t t : {1, 2, 3}) {
    buffer.push(reading(t));
    EXPECT_EQ(forward_while_down(buffer, publisher), 0U);
  }
  EXPECT_EQ(buffer.size(), 3U);

  broker.start();
  Subscriber readings(broker.uri(), "readings");
  EXPECT_EQ(forward(buffer, publisher, 10), 3U);
  EXPECT_EQ(buffer.size(), 0U);
  EXPECT_EQ(received_times(readings, 1), (std::vector<std::int64_t>{3, 2, 1}));
  // The restarted broker forgot everything; the reconnect said "online" again.
  EXPECT_EQ(retained_status(broker.uri()), "online");
}

// A batch the broker never acknowledged must stay buffered, even though the
// connection still looks up and nothing threw.
TEST(BrokerOutageTest, UnacknowledgedBatchStaysBuffered) {
  const TempFile file("unacknowledged_test");
  Buffer buffer(file.path(), 100);
  const Broker broker;
  MqttPublisher publisher(config(broker.uri(), 1s));
  buffer.push(reading(1));
  EXPECT_EQ(forward(buffer, publisher, 10), 1U);

  broker.pause();
  buffer.push(reading(2));
  EXPECT_EQ(forward(buffer, publisher, 10), 0U);
  EXPECT_EQ(buffer.size(), 1U);
  broker.resume();
}

// A long outage at volume: the buffer overflows, keeps the newest readings,
// and drains them all in batches, each exactly once and newest first.
TEST(BrokerOutageTest, LongOutageKeepsTheNewestAndDeliversEachOnce) {
  constexpr std::int64_t kReadings = 2000;
  constexpr std::size_t kKept = 500;
  constexpr std::size_t kBatch = 100;
  const TempFile file("long_outage_test");
  Buffer buffer(file.path(), kKept);
  for (std::int64_t t = 1; t <= kReadings; ++t) {
    buffer.push(reading(t));
  }
  EXPECT_EQ(buffer.dropped(), kReadings - kKept);

  const Broker broker;
  Subscriber readings(broker.uri(), "readings");
  MqttPublisher publisher(config(broker.uri()));
  // Bounded, so a forward() that stops removing fails instead of hanging.
  for (std::size_t i = 0; i < kKept / kBatch; ++i) {
    EXPECT_EQ(forward(buffer, publisher, kBatch), kBatch);
  }
  EXPECT_EQ(forward(buffer, publisher, kBatch), 0U);
  std::vector<std::int64_t> newest;
  for (std::int64_t t = kReadings; t > kReadings - static_cast<std::int64_t>(kKept); --t) {
    newest.push_back(t);
  }
  EXPECT_EQ(received_times(readings, kKept / kBatch), newest);
  EXPECT_FALSE(readings.next(100ms)) << "a batch arrived twice";
}
