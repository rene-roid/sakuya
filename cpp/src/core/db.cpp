#include "core/db.hpp"

#include <sqlite3.h>

#include <cmath>

namespace sakuya {

/** Queries with lists in them come in many lengths; past this many, start over. */
static constexpr std::size_t MAX_IDLE = 600;

Cursor::Cursor(Cursor&& other) noexcept : db_(other.db_), sql_(std::move(other.sql_)), stmt_(other.stmt_) { other.stmt_ = nullptr; }
Cursor::~Cursor() {
  if (stmt_) db_->giveBack(sql_, stmt_);
}

bool Cursor::next() {
  const int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_ROW) return true;
  if (rc == SQLITE_DONE) return false;
  db_->fail(sql_);
}

int Cursor::columns() const { return sqlite3_column_count(stmt_); }
std::string_view Cursor::name(int col) const { return sqlite3_column_name(stmt_, col); }
bool Cursor::isNull(int col) const { return sqlite3_column_type(stmt_, col) == SQLITE_NULL; }
i64 Cursor::i(int col) const { return sqlite3_column_int64(stmt_, col); }
double Cursor::d(int col) const { return sqlite3_column_double(stmt_, col); }
std::string_view Cursor::sv(int col) const {
  const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, col));
  return text ? std::string_view(text, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, col))) : std::string_view();
}
std::string Cursor::s(int col) const { return std::string(sv(col)); }
std::span<const std::uint8_t> Cursor::blob(int col) const {
  const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt_, col));
  return {data, data ? static_cast<std::size_t>(sqlite3_column_bytes(stmt_, col)) : 0};
}
std::optional<i64> Cursor::oi(int col) const { return isNull(col) ? std::nullopt : std::optional(i(col)); }
std::optional<double> Cursor::od(int col) const { return isNull(col) ? std::nullopt : std::optional(d(col)); }
std::optional<std::string> Cursor::os(int col) const { return isNull(col) ? std::nullopt : std::optional(s(col)); }

Json Cursor::json(int col) const {
  switch (sqlite3_column_type(stmt_, col)) {
    case SQLITE_INTEGER: return i(col);
    case SQLITE_FLOAT: return d(col);
    case SQLITE_TEXT: return s(col);
    default: return nullptr;
  }
}

void Cursor::write(std::string& out, int col) const {
  switch (sqlite3_column_type(stmt_, col)) {
    case SQLITE_INTEGER: return writeInteger(out, i(col));
    case SQLITE_FLOAT: return writeNumber(out, d(col));
    case SQLITE_TEXT: return writeText(out, sv(col));
    default: out += "null";
  }
}

Json Cursor::row() const {
  Json out = Json::object();
  for (int c = 0; c < columns(); c++) out[std::string(name(c))] = json(c);
  return out;
}

void Cursor::bind(int at, std::nullptr_t) {
  if (sqlite3_bind_null(stmt_, at)) db_->fail(sql_);
}
void Cursor::bind(int at, i64 v) {
  if (sqlite3_bind_int64(stmt_, at, v)) db_->fail(sql_);
}
void Cursor::bind(int at, double v) {
  // A whole number is stored as one, the way bun:sqlite did: a cursor or a total compares and prints the same.
  if (v == std::floor(v) && std::fabs(v) < 9007199254740992.0) return bind(at, static_cast<i64>(v));
  if (sqlite3_bind_double(stmt_, at, v)) db_->fail(sql_);
}
void Cursor::bind(int at, std::string_view v) {
  if (sqlite3_bind_text64(stmt_, at, v.data() ? v.data() : "", v.size(), SQLITE_TRANSIENT, SQLITE_UTF8)) db_->fail(sql_);
}
void Cursor::bind(int at, const Blob& v) {
  if (sqlite3_bind_blob64(stmt_, at, v.empty() ? reinterpret_cast<const void*>("") : v.data(), v.size(), SQLITE_TRANSIENT))
    db_->fail(sql_);
}
void Cursor::bind(int at, const Value& v) {
  std::visit([&](const auto& item) { bindArg(at, item); }, v);
}
void Cursor::checkBound(int count) const {
  // One left out would silently be NULL.
  if (count != sqlite3_bind_parameter_count(stmt_))
    throw DbError("Wrong number of parameters (" + std::to_string(count) + ") for: " + sql_);
}

Db::Db(const std::string& path, bool readOnly) {
  const int flags = readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  if (sqlite3_open_v2(path.c_str(), &db_, flags, nullptr)) {
    const std::string why = db_ ? sqlite3_errmsg(db_) : "out of memory";
    sqlite3_close_v2(db_);
    db_ = nullptr;
    throw DbError("Could not open " + path + ": " + why);
  }
}

Db::~Db() { close(); }

void Db::dropStatements() {
  for (auto& [sql, stmt] : idle_) sqlite3_finalize(stmt);
  idle_.clear();
}

void Db::close() {
  if (!db_) return;
  dropStatements();
  sqlite3_close_v2(db_);
  db_ = nullptr;
}

void Db::fail(const std::string& sql) const {
  throw DbError(std::string(sqlite3_errmsg(db_)) + " in: " + sql.substr(0, 400));
}

Cursor Db::prepare(std::string sql) {
  if (!db_) throw DbError("The database is closed");
  if (auto it = idle_.find(sql); it != idle_.end()) {
    sqlite3_stmt* stmt = it->second;
    idle_.erase(it);
    return Cursor(*this, std::move(sql), stmt);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v3(db_, sql.data(), static_cast<int>(sql.size()), SQLITE_PREPARE_PERSISTENT, &stmt, nullptr)) fail(sql);
  return Cursor(*this, std::move(sql), stmt);
}

void Db::giveBack(const std::string& sql, sqlite3_stmt* stmt) {
  sqlite3_reset(stmt);
  if (!db_) {
    sqlite3_finalize(stmt);
    return;
  }
  sqlite3_clear_bindings(stmt);
  if (idle_.size() >= MAX_IDLE) dropStatements();
  idle_.emplace(sql, stmt);
}

void Db::exec(const std::string& sql) {
  char* message = nullptr;
  if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &message)) {
    const std::string why = message ? message : "unknown error";
    sqlite3_free(message);
    throw DbError(why + " in: " + sql.substr(0, 400));
  }
}

i64 Db::changes() const { return sqlite3_changes64(db_); }
i64 Db::lastId() const { return sqlite3_last_insert_rowid(db_); }

void Db::begin() {
  // A savepoint starts a deferred transaction of its own; the outer one takes the write lock at the first write.
  run(depth_ ? "SAVEPOINT s" + std::to_string(depth_) : "BEGIN");
  depth_++;
}
void Db::commit() {
  try {
    run(depth_ > 1 ? "RELEASE s" + std::to_string(depth_ - 1) : "COMMIT");
    depth_--;
  } catch (...) {
    rollback();
    throw;
  }
}
void Db::rollback() {
  depth_--;
  // SQLite has already rolled back by itself after some errors, a full disk among them.
  if (sqlite3_get_autocommit(db_)) return;
  if (depth_) {
    const std::string name = "s" + std::to_string(depth_);
    exec("ROLLBACK TO " + name + "; RELEASE " + name);
  } else {
    exec("ROLLBACK");
  }
}

}  // namespace sakuya
