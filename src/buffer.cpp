#include "buffer.hpp"

#include <SQLiteCpp/Statement.h>
#include <SQLiteCpp/Transaction.h>

#include <algorithm>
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

Buffer::Buffer(const std::string& path, std::size_t max_rows)
    : max_rows_(checked(max_rows)),
      // SQLiteCpp defines its open flags as int.
      // NOLINTNEXTLINE(bugprone-signed-bitwise)
      db_(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE) {
  // AUTOINCREMENT: SQLite then never hands out a seq again, not even the
  // highest after it was removed.
  db_.exec(
      "CREATE TABLE IF NOT EXISTS readings ("
      "seq INTEGER PRIMARY KEY AUTOINCREMENT, payload BLOB NOT NULL)");
}

std::int64_t Buffer::push(const std::string& payload) {
  // One transaction: even a crash between the two statements never leaves
  // more than max_rows records. Rolls back if anything below throws.
  SQLite::Transaction transaction(db_);
  SQLite::Statement insert(db_, "INSERT INTO readings (payload) VALUES (?)");
  // As a blob: a serialized protobuf is bytes, not text.
  insert.bind(1, payload.data(), static_cast<int>(payload.size()));
  insert.exec();
  const std::int64_t seq = db_.getLastInsertRowid();

  SQLite::Statement trim(db_,
                         "DELETE FROM readings WHERE seq IN "
                         "(SELECT seq FROM readings ORDER BY seq DESC LIMIT -1 OFFSET ?)");
  trim.bind(1, static_cast<std::int64_t>(max_rows_));
  const int trimmed = trim.exec();

  transaction.commit();
  dropped_ += static_cast<std::uint64_t>(trimmed);
  return seq;
}

std::vector<Record> Buffer::newest(std::size_t n) const {
  SQLite::Statement select(db_, "SELECT seq, payload FROM readings ORDER BY seq DESC LIMIT ?");
  select.bind(1, static_cast<std::int64_t>(std::min(n, max_rows_)));
  std::vector<Record> records;
  while (select.executeStep()) {
    records.push_back({select.getColumn(0).getInt64(), select.getColumn(1).getString()});
  }
  return records;
}

void Buffer::remove(std::int64_t seq) {
  SQLite::Statement erase(db_, "DELETE FROM readings WHERE seq = ?");
  erase.bind(1, seq);
  erase.exec();
}

std::size_t Buffer::size() const {
  SQLite::Statement count(db_, "SELECT COUNT(*) FROM readings");
  count.executeStep();  // COUNT(*) always returns exactly one row
  return static_cast<std::size_t>(count.getColumn(0).getInt64());
}

}  // namespace bridge
