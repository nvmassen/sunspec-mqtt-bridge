#pragma once

// Store-and-forward buffer for readings that are not yet acknowledged by the
// broker, in an SQLite file so they survive a restart.

#include <SQLiteCpp/Database.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bridge {

struct Record {
  // Never reused by this buffer, also not across restarts, so a late PUBACK
  // for a removed record can't remove a newer one that got its seq.
  std::int64_t seq;
  std::string payload;
};

inline bool operator==(const Record& a, const Record& b) {
  return a.seq == b.seq && a.payload == b.payload;
}

// Not thread-safe: owned by the publisher thread. Database errors throw
// SQLite::Exception, a std::runtime_error.
class Buffer {
 public:
  // Throws std::invalid_argument unless 1 <= max_rows <= INT64_MAX.
  Buffer(const std::string& path, std::size_t max_rows);

  // Returns the new record's seq. When full, the oldest records make room:
  // after an outage the current state matters more than the start of it.
  std::int64_t push(const std::string& payload);
  // Up to `n` records, newest first; they stay until remove().
  [[nodiscard]] std::vector<Record> newest(std::size_t n) const;
  // Call after the broker acknowledged the record. An unknown seq is a no-op.
  void remove(std::int64_t seq);

  [[nodiscard]] std::size_t size() const;
  // Records dropped by push() to make room, since this Buffer was opened.
  [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

 private:
  std::size_t max_rows_;  // before db_: checked before the file is opened
  SQLite::Database db_;
  std::uint64_t dropped_ = 0;
};

}  // namespace bridge
