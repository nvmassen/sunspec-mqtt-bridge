#pragma once

// Store-and-forward buffer for readings that are not yet acknowledged by the
// broker, in an SQLite file so they survive a restart.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;  // keeps sqlite3.h out of every file that uses the buffer

namespace bridge {

class BufferError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct Record {
  // Never reused, also not across restarts, so consumers can drop duplicates
  // by it: a reading is published again if its PUBACK was lost.
  std::int64_t seq;
  std::string payload;
};

inline bool operator==(const Record& a, const Record& b) {
  return a.seq == b.seq && a.payload == b.payload;
}

// Not thread-safe: owned by the publisher thread.
class Buffer {
 public:
  // Throws std::invalid_argument for max_rows 0, BufferError if the file
  // cannot be opened or is not an SQLite database.
  Buffer(const std::string& path, std::size_t max_rows);

  // Returns the new record's seq. When full, the oldest records make room:
  // after an outage the current state matters more than the start of it.
  std::int64_t push(std::string_view payload);
  // Up to `n` records, newest first; they stay until remove().
  [[nodiscard]] std::vector<Record> newest(std::size_t n) const;
  // Call after the broker acknowledged the record. An unknown seq is a no-op.
  void remove(std::int64_t seq);

  [[nodiscard]] std::size_t size() const;
  // Records dropped by push() to make room, since this Buffer was opened.
  [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

 private:
  struct Close {
    void operator()(sqlite3* db) const noexcept;
  };
  void exec(const char* sql);

  std::unique_ptr<sqlite3, Close> db_;
  std::size_t max_rows_;
  std::uint64_t dropped_ = 0;
};

}  // namespace bridge
