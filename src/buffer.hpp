#pragma once

// Store-and-forward buffer for readings that are not yet acknowledged by the
// broker. The newest wait in memory, so a reachable broker costs no flash
// writes; the oldest spill into an SQLite file, which survives a restart. A
// crash loses what is in memory; a clean stop calls flush().

#include <SQLiteCpp/Database.h>

#include <cstddef>
#include <cstdint>
#include <deque>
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
  // Up to `memory_rows` in memory, then up to `max_rows` in the file at
  // `path`; with 0 in memory, every reading goes to the file at once.
  // Throws std::invalid_argument unless 1 <= max_rows <= INT64_MAX.
  Buffer(const std::string& path, std::size_t max_rows, std::size_t memory_rows = 0);

  // Returns the new record's seq. When full, the oldest records make room:
  // after an outage the current state matters more than the start of it.
  std::int64_t push(const std::string& payload);
  // Up to `n` records, oldest first; they stay until remove().
  [[nodiscard]] std::vector<Record> oldest(std::size_t n) const;
  // Call after the broker acknowledged the record. An unknown seq is a no-op.
  void remove(std::int64_t seq);
  // Moves every record in memory to the file, for the next run.
  void flush();

  [[nodiscard]] std::size_t size() const;
  // Records dropped by push() to make room, since this Buffer was opened.
  [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

 private:
  void spill(std::size_t n);

  std::size_t max_rows_;  // before db_: checked before the file is opened
  std::size_t memory_rows_;
  SQLite::Database db_;
  // Always newer than every record in the file: only its oldest spill. That
  // keeps oldest() a read of the file, then of memory.
  std::deque<Record> memory_;
  std::int64_t next_seq_ = 1;
  std::uint64_t dropped_ = 0;
};

}  // namespace bridge
