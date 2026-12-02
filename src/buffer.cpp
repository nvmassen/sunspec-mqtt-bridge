#include "buffer.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <limits>

namespace bridge {
namespace {

[[noreturn]] void fail(sqlite3* db, const char* what) {
  throw BufferError(std::string(what) + ": " + sqlite3_errmsg(db));
}

void check(sqlite3* db, int rc, const char* what) {
  if (rc != SQLITE_OK) {
    fail(db, what);
  }
}

struct Finalize {
  void operator()(sqlite3_stmt* stmt) const noexcept { sqlite3_finalize(stmt); }
};
using Statement = std::unique_ptr<sqlite3_stmt, Finalize>;

Statement prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* stmt = nullptr;
  check(db, sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr), sql);
  return Statement(stmt);
}

void bind(sqlite3* db, sqlite3_stmt* stmt, int index, std::int64_t value) {
  check(db, sqlite3_bind_int64(stmt, index, value), "bind");
}

void step_until_done(sqlite3* db, sqlite3_stmt* stmt) {
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    fail(db, sqlite3_sql(stmt));
  }
}

}  // namespace

void Buffer::Close::operator()(sqlite3* db) const noexcept { sqlite3_close(db); }

Buffer::Buffer(const std::string& path, std::size_t max_rows) : max_rows_(max_rows) {
  if (max_rows == 0 || max_rows > std::numeric_limits<std::int64_t>::max()) {
    throw std::invalid_argument("Buffer: max_rows must be at least 1");
  }
  sqlite3* db = nullptr;
  const int rc =
      sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
  db_.reset(db);  // the handle must be closed even when opening failed
  check(db, rc, "open");
  // AUTOINCREMENT: SQLite then never hands out a seq again, not even the
  // highest after it was removed, which deduplication by seq depends on.
  exec(
      "CREATE TABLE IF NOT EXISTS readings ("
      "seq INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL)");
}

std::int64_t Buffer::push(std::string_view payload) {
  sqlite3* db = db_.get();
  // One transaction: even a crash between the two statements never leaves
  // more than max_rows records.
  exec("BEGIN");
  try {
    const auto insert = prepare(db, "INSERT INTO readings (payload) VALUES (?)");
    // SQLITE_STATIC: no copy, the statement is done before payload goes away.
    check(db,
          sqlite3_bind_text64(insert.get(), 1, payload.data(), payload.size(), SQLITE_STATIC,
                              SQLITE_UTF8),
          "bind");
    step_until_done(db, insert.get());
    const std::int64_t seq = sqlite3_last_insert_rowid(db);

    const auto trim = prepare(db,
                              "DELETE FROM readings WHERE seq IN "
                              "(SELECT seq FROM readings ORDER BY seq DESC LIMIT -1 OFFSET ?)");
    bind(db, trim.get(), 1, static_cast<std::int64_t>(max_rows_));
    step_until_done(db, trim.get());
    const auto trimmed = static_cast<std::uint64_t>(sqlite3_changes(db));

    exec("COMMIT");
    dropped_ += trimmed;
    return seq;
  } catch (...) {
    sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    throw;
  }
}

std::vector<Record> Buffer::newest(std::size_t n) const {
  sqlite3* db = db_.get();
  const auto select = prepare(db, "SELECT seq, payload FROM readings ORDER BY seq DESC LIMIT ?");
  bind(db, select.get(), 1, static_cast<std::int64_t>(std::min(n, max_rows_)));
  std::vector<Record> records;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(select.get())) == SQLITE_ROW) {
    // SQLite hands out UTF-8 text as unsigned char.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(select.get(), 1));
    const auto bytes = static_cast<std::size_t>(sqlite3_column_bytes(select.get(), 1));
    records.push_back({
        sqlite3_column_int64(select.get(), 0),
        text != nullptr ? std::string(text, bytes) : std::string(),
    });
  }
  if (rc != SQLITE_DONE) {
    fail(db, "select");
  }
  return records;
}

void Buffer::remove(std::int64_t seq) {
  sqlite3* db = db_.get();
  const auto erase = prepare(db, "DELETE FROM readings WHERE seq = ?");
  bind(db, erase.get(), 1, seq);
  step_until_done(db, erase.get());
}

std::size_t Buffer::size() const {
  sqlite3* db = db_.get();
  const auto count = prepare(db, "SELECT COUNT(*) FROM readings");
  if (sqlite3_step(count.get()) != SQLITE_ROW) {
    fail(db, "count");
  }
  return static_cast<std::size_t>(sqlite3_column_int64(count.get(), 0));
}

void Buffer::exec(const char* sql) {
  check(db_.get(), sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr), sql);
}

}  // namespace bridge
