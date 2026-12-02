#include "buffer.hpp"

#include <SQLiteCpp/Exception.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace bridge {
// Found by argument-dependent lookup, see guard_rails_test.cpp.
// NOLINTNEXTLINE(misc-use-anonymous-namespace)
static void PrintTo(const Record& r, std::ostream* os) {
  *os << "{" << r.seq << ", \"" << r.payload << "\"}";
}
}  // namespace bridge

using bridge::Buffer;
using bridge::Record;
namespace fs = std::filesystem;

namespace {

// Each test gets its own file, so tests can run in parallel.
class BufferTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    path_ = fs::temp_directory_path() /
            ("buffer_test_" + std::string(info->name()) + "_" + std::to_string(::getpid()) + ".db");
    TearDown();  // a crashed earlier run may have left the files behind
  }
  void TearDown() override {
    for (const char* suffix : {"", "-wal", "-shm"}) {
      fs::remove(path_.string() + suffix);
    }
  }
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  fs::path path_;
};

std::vector<std::string> payloads(const std::vector<Record>& records) {
  std::vector<std::string> out;
  out.reserve(records.size());
  for (const auto& r : records) {
    out.push_back(r.payload);
  }
  return out;
}

}  // namespace

TEST_F(BufferTest, NewestFirst) {
  Buffer b(path(), 10);
  const auto a = b.push("a");
  b.push("b");
  const auto c = b.push("c");
  EXPECT_LT(a, c);
  EXPECT_EQ(b.newest(2), (std::vector<Record>{{c, "c"}, {c - 1, "b"}}));
}

TEST_F(BufferTest, RemoveAfterAcknowledge) {
  Buffer b(path(), 10);
  const auto a = b.push("a");
  b.push("b");
  b.remove(a);
  b.remove(a);  // a second PUBACK for the same record is harmless
  EXPECT_EQ(payloads(b.newest(10)), std::vector<std::string>{"b"});
  EXPECT_EQ(b.size(), 1U);
}

TEST_F(BufferTest, FullBufferDropsTheOldest) {
  Buffer b(path(), 3);
  for (const char* p : {"1", "2", "3", "4", "5"}) {
    b.push(p);
  }
  EXPECT_EQ(payloads(b.newest(10)), (std::vector<std::string>{"5", "4", "3"}));
  EXPECT_EQ(b.size(), 3U);
  EXPECT_EQ(b.dropped(), 2U);
}

// A seq must not come back after a restart, or a consumer that already saw it
// would drop a new reading as a duplicate.
TEST_F(BufferTest, SurvivesARestartWithoutReusingSeq) {
  std::int64_t last = 0;
  {
    Buffer b(path(), 10);
    b.push("kept");
    last = b.push("acknowledged");
    b.remove(last);
  }
  Buffer b(path(), 10);
  EXPECT_EQ(payloads(b.newest(10)), std::vector<std::string>{"kept"});
  EXPECT_GT(b.push("new"), last);
}

TEST_F(BufferTest, KeepsBinaryPayloadsIntact) {
  Buffer b(path(), 10);
  const std::string bytes("\x08\x00\xff\x80", 4);  // a NUL and invalid UTF-8
  b.push(bytes);
  EXPECT_EQ(b.newest(1).at(0).payload, bytes);
}

TEST_F(BufferTest, RejectsWhatCannotWork) {
  EXPECT_THROW(Buffer(path(), 0), std::invalid_argument);
  std::ofstream(path()) << "not an SQLite file, e.g. a wrong path in the config";
  EXPECT_THROW(Buffer(path(), 10), SQLite::Exception);
}
