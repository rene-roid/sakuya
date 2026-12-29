#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"

struct sqlite3;
struct sqlite3_stmt;

namespace sakuya {

struct DbError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

using Blob = std::vector<std::uint8_t>;
/** One bound parameter of a query built at run time. A vector of them can be passed in place of the arguments. */
using Value = std::variant<std::nullptr_t, i64, double, std::string, Blob>;
using Values = std::vector<Value>;

/**
 * A running query. `while (c.next()) … c.i(0) …`. Holds a prepared statement and gives it back for reuse
 * when it goes out of scope. Text from `sv` is only valid until the next `next()`.
 */
class Cursor {
 public:
  Cursor(Cursor&& other) noexcept;
  ~Cursor();
  Cursor(const Cursor&) = delete;

  bool next();
  int columns() const;
  std::string_view name(int col) const;

  bool isNull(int col) const;
  i64 i(int col) const;
  double d(int col) const;
  std::string s(int col) const;
  std::string_view sv(int col) const;
  std::span<const std::uint8_t> blob(int col) const;
  std::optional<i64> oi(int col) const;
  std::optional<double> od(int col) const;
  std::optional<std::string> os(int col) const;
  /** Whatever is there: null, whole number, double or text. */
  Json json(int col) const;
  /** The same, as JSON text. */
  void write(std::string& out, int col) const;
  /** The whole row, under its column names (`SELECT created_at AS createdAt`). */
  Json row() const;

 private:
  friend class Db;
  Cursor(class Db& db, std::string sql, sqlite3_stmt* stmt) : db_(&db), sql_(std::move(sql)), stmt_(stmt) {}
  void bind(int at, std::nullptr_t);
  void bind(int at, i64 v);
  void bind(int at, double v);
  void bind(int at, std::string_view v);
  void bind(int at, const Blob& v);
  void bind(int at, const Value& v);
  void bind(int at, const Json& v) = delete;
  void checkBound(int count) const;

  template <class T>
  int bindArg(int at, const T& v) {
    if constexpr (std::is_same_v<T, Values>) {
      for (const auto& item : v) bind(at++, item);
      return at;
    } else if constexpr (std::is_same_v<T, std::vector<i64>>) {
      for (const auto item : v) bind(at++, item);
      return at;
    } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
      for (const auto& item : v) bind(at++, std::string_view(item));
      return at;
    } else if constexpr (requires { v.has_value(); *v; }) {
      return v ? bindArg(at, *v) : (bind(at, nullptr), at + 1);
    } else if constexpr (std::is_same_v<T, std::nullptr_t>) {
      bind(at, nullptr);
    } else if constexpr (std::is_same_v<T, bool> || std::is_integral_v<T>) {
      bind(at, static_cast<i64>(v));
    } else if constexpr (std::is_floating_point_v<T>) {
      bind(at, static_cast<double>(v));
    } else if constexpr (std::is_convertible_v<const T&, std::string_view>) {
      bind(at, std::string_view(v));
    } else {
      bind(at, v);
    }
    return at + 1;
  }

  class Db* db_;
  std::string sql_;
  sqlite3_stmt* stmt_;
};

/**
 * One SQLite connection. Only for the thread holding the app lock (or a connection nobody else knows of).
 *
 * Arguments bind in order: numbers, strings, std::nullopt/optional, Blob, and lists (Values,
 * vector<i64>, vector<string>), which take one `?` per item. Statements are prepared once and kept.
 */
class Db {
 public:
  explicit Db(const std::string& path, bool readOnly = false);
  ~Db();
  Db(const Db&) = delete;

  template <class... Args>
  Cursor query(std::string sql, const Args&... args) {
    Cursor c = prepare(std::move(sql));
    int at = 1;
    ((at = c.bindArg(at, args)), ...);
    c.checkBound(at - 1);
    return c;
  }

  /** Runs a statement; the number of rows it changed. */
  template <class... Args>
  i64 run(std::string sql, const Args&... args) {
    Cursor c = query(std::move(sql), args...);
    while (c.next()) {
    }
    return changes();
  }

  template <class... Args>
  std::vector<i64> ids(std::string sql, const Args&... args) {
    std::vector<i64> out;
    for (Cursor c = query(std::move(sql), args...); c.next();) out.push_back(c.i(0));
    return out;
  }
  template <class... Args>
  std::vector<std::string> strings(std::string sql, const Args&... args) {
    std::vector<std::string> out;
    for (Cursor c = query(std::move(sql), args...); c.next();) out.push_back(c.s(0));
    return out;
  }
  /** The first column of the first row; null when there is no row, or it is NULL. */
  template <class... Args>
  std::optional<i64> getInt(std::string sql, const Args&... args) {
    Cursor c = query(std::move(sql), args...);
    return c.next() ? c.oi(0) : std::nullopt;
  }
  template <class... Args>
  std::optional<std::string> getText(std::string sql, const Args&... args) {
    Cursor c = query(std::move(sql), args...);
    return c.next() ? c.os(0) : std::nullopt;
  }
  /** For COUNT and SUM, which always give a row. */
  template <class... Args>
  i64 count(std::string sql, const Args&... args) {
    return getInt(std::move(sql), args...).value_or(0);
  }
  /** Rows as objects under their column names. */
  template <class... Args>
  Json rows(std::string sql, const Args&... args) {
    Json out = Json::array();
    for (Cursor c = query(std::move(sql), args...); c.next();) out.push_back(c.row());
    return out;
  }
  /** The first row as an object, or null. */
  template <class... Args>
  Json rowOrNull(std::string sql, const Args&... args) {
    Cursor c = query(std::move(sql), args...);
    return c.next() ? c.row() : Json(nullptr);
  }

  /** One or more statements without parameters. */
  void exec(const std::string& sql);

  i64 changes() const;
  i64 lastId() const;

  /** All of it or, when `fn` throws, none of it. Can be nested. Never let go of the app lock inside. */
  template <class Fn>
  auto transaction(Fn&& fn) -> decltype(fn()) {
    begin();
    if constexpr (std::is_void_v<decltype(fn())>) {
      try {
        fn();
      } catch (...) {
        rollback();
        throw;
      }
      commit();
    } else {
      auto result = [&] {
        try {
          return fn();
        } catch (...) {
          rollback();
          throw;
        }
      }();
      commit();
      return result;
    }
  }

  void close();
  bool isOpen() const { return db_ != nullptr; }
  sqlite3* handle() const { return db_; }

 private:
  friend class Cursor;
  Cursor prepare(std::string sql);
  void giveBack(const std::string& sql, sqlite3_stmt* stmt);
  void begin();
  void commit();
  void rollback();
  void dropStatements();
  [[noreturn]] void fail(const std::string& sql) const;

  sqlite3* db_ = nullptr;
  int depth_ = 0;
  std::unordered_multimap<std::string, sqlite3_stmt*> idle_;
};

}  // namespace sakuya
