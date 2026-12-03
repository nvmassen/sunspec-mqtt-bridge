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

TEST_F(BufferTest, OldestFirst) {
  Buffer b(path(), 10);
  const auto a = b.push("a");
  b.push("b");
  const auto c = b.push("c");
  EXPECT_LT(a, c);
  EXPECT_EQ(b.oldest(2), (std::vector<Record>{{a, "a"}, {a + 1, "b"}}));
}

TEST_F(BufferTest, RemoveAfterAcknowledge) {
  Buffer b(path(), 10);
  const auto a = b.push("a");
  b.push("b");
  b.remove(a);
  b.remove(a);  // a second PUBACK for the same record is harmless
  EXPECT_EQ(payloads(b.oldest(10)), std::vector<std::string>{"b"});
  EXPECT_EQ(b.size(), 1U);
}

TEST_F(BufferTest, FullBufferDropsTheOldest) {
  Buffer b(path(), 3);
  for (const char* p : {"1", "2", "3", "4", "5"}) {
    b.push(p);
  }
  EXPECT_EQ(payloads(b.oldest(10)), (std::vector<std::string>{"3", "4", "5"}));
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
  EXPECT_EQ(payloads(b.oldest(10)), std::vector<std::string>{"kept"});
  EXPECT_GT(b.push("new"), last);
}

// While the broker keeps up, nothing reaches the file: no flash writes.
TEST_F(BufferTest, NewestWaitInMemoryOldestSpillToTheFile) {
  Buffer b(path(), 10, 2);
  for (const char* p : {"1", "2", "3"}) {
    b.push(p);
  }
  EXPECT_EQ(payloads(b.oldest(10)), (std::vector<std::string>{"1", "2", "3"}));
  EXPECT_EQ(payloads(Buffer(path(), 10).oldest(10)), std::vector<std::string>{"1"});
}

// Oldest first across both: the file holds the start of an outage.
TEST_F(BufferTest, FullOnBothDropsTheOldest) {
  Buffer b(path(), 2, 2);
  for (const char* p : {"1", "2", "3", "4", "5", "6"}) {
    b.push(p);
  }
  EXPECT_EQ(payloads(b.oldest(3)), (std::vector<std::string>{"3", "4", "5"}));
  EXPECT_EQ(b.size(), 4U);
  EXPECT_EQ(b.dropped(), 2U);
}

// forward() reads a batch, then removes it after the PUBACK; a record that
// spilled in between must still go.
TEST_F(BufferTest, RemovesARecordThatSpilledAfterItWasRead) {
  Buffer b(path(), 10, 1);
  b.push("a");
  const auto batch = b.oldest(1);
  b.push("b");  // a spills
  b.remove(batch.at(0).seq);
  EXPECT_EQ(payloads(b.oldest(10)), std::vector<std::string>{"b"});
}

// A clean stop keeps everything, in order, and seqs carry on after it.
TEST_F(BufferTest, FlushKeepsMemoryForTheNextRun) {
  std::int64_t last = 0;
  {
    Buffer b(path(), 10, 10);
    b.push("1");
    last = b.push("2");
    b.flush();
  }
  Buffer b(path(), 10, 10);
  EXPECT_EQ(payloads(b.oldest(10)), (std::vector<std::string>{"1", "2"}));
  EXPECT_GT(b.push("3"), last);
}

TEST_F(BufferTest, KeepsBinaryPayloadsIntact) {
  Buffer b(path(), 10);
  const std::string bytes("\x08\x00\xff\x80", 4);  // a NUL and invalid UTF-8
  b.push(bytes);
  EXPECT_EQ(b.oldest(1).at(0).payload, bytes);
}

TEST_F(BufferTest, RejectsWhatCannotWork) {
  EXPECT_THROW(Buffer(path(), 0), std::invalid_argument);
  std::ofstream(path()) << "not an SQLite file, e.g. a wrong path in the config";
  EXPECT_THROW(Buffer(path(), 10), SQLite::Exception);
}
