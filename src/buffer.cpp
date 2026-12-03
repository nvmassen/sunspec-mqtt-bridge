#include "buffer.hpp"

#include <SQLiteCpp/Statement.h>
#include <SQLiteCpp/Transaction.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <stdexcept>

namespace bridge {
namespace {

std::size_t checked(std::size_t max_rows) {
  // SQLite counts in int64; a larger value would wrap and empty the buffer.
  if (max_rows == 0 || max_rows > std::numeric_limits<std::int64_t>::max()) {
    throw std::invalid_argument("Buffer: max_rows must be between 1 and INT64_MAX");
  }
  return max_rows;
}

}  // namespace

Buffer::Buffer(const std::string& path, std::size_t max_rows, std::size_t memory_rows)
    : max_rows_(checked(max_rows)),
      memory_rows_(memory_rows),
      // SQLiteCpp defines its open flags as int.
      // NOLINTNEXTLINE(bugprone-signed-bitwise)
      db_(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE) {
  // AUTOINCREMENT: SQLite then remembers the highest seq ever stored, also
  // after it was removed, and seqs carry on from there after a restart.
  db_.exec(
      "CREATE TABLE IF NOT EXISTS readings ("
      "seq INTEGER PRIMARY KEY AUTOINCREMENT, payload BLOB NOT NULL)");
  SQLite::Statement last(db_, "SELECT seq FROM sqlite_sequence WHERE name = 'readings'");
  if (last.executeStep()) {
    next_seq_ = last.getColumn(0).getInt64() + 1;
  }
}

std::int64_t Buffer::push(const std::string& payload) {
  const std::int64_t seq = next_seq_++;
  memory_.push_back({seq, payload});
  if (memory_.size() > memory_rows_) {
    spill(memory_.size() - memory_rows_);
  }
  return seq;
}

void Buffer::spill(std::size_t n) {
  // One transaction: even a crash between the statements never leaves more
  // than max_rows records. Rolls back if anything below throws, and the
  // records stay in memory.
  SQLite::Transaction transaction(db_);
  SQLite::Statement insert(db_, "INSERT INTO readings (seq, payload) VALUES (?, ?)");
  for (std::size_t i = 0; i < n; ++i) {
    const auto& r = memory_[i];
    insert.bind(1, r.seq);  // kept, so a remove() for it still finds it
    // As a blob: a serialized protobuf is bytes, not text.
    insert.bind(2, r.payload.data(), static_cast<int>(r.payload.size()));
    insert.exec();
    insert.reset();
  }
  SQLite::Statement trim(db_,
                         "DELETE FROM readings WHERE seq IN "
                         "(SELECT seq FROM readings ORDER BY seq DESC LIMIT -1 OFFSET ?)");
  trim.bind(1, static_cast<std::int64_t>(max_rows_));
  const int trimmed = trim.exec();

  transaction.commit();
  memory_.erase(memory_.begin(), memory_.begin() + static_cast<std::ptrdiff_t>(n));
  dropped_ += static_cast<std::uint64_t>(trimmed);
}

void Buffer::flush() {
  if (!memory_.empty()) {
    spill(memory_.size());
  }
}

std::vector<Record> Buffer::oldest(std::size_t n) const {
  SQLite::Statement select(db_, "SELECT seq, payload FROM readings ORDER BY seq LIMIT ?");
  select.bind(1, static_cast<std::int64_t>(std::min(n, max_rows_)));
  std::vector<Record> records;
  while (select.executeStep()) {
    records.push_back({select.getColumn(0).getInt64(), select.getColumn(1).getString()});
  }
  for (auto r = memory_.begin(); records.size() < n && r != memory_.end(); ++r) {
    records.push_back(*r);
  }
  return records;
}

void Buffer::remove(std::int64_t seq) {
  // A record read from memory may have spilled since; its seq says where it is.
  if (!memory_.empty() && seq >= memory_.front().seq) {
    const auto r = std::find_if(memory_.begin(), memory_.end(),
                                [seq](const Record& m) { return m.seq == seq; });
    if (r != memory_.end()) {
      memory_.erase(r);
    }
    return;
  }
  SQLite::Statement erase(db_, "DELETE FROM readings WHERE seq = ?");
  erase.bind(1, seq);
  erase.exec();
}

std::size_t Buffer::size() const {
  SQLite::Statement count(db_, "SELECT COUNT(*) FROM readings");
  count.executeStep();  // COUNT(*) always returns exactly one row
  return static_cast<std::size_t>(count.getColumn(0).getInt64()) + memory_.size();
}

}  // namespace bridge
