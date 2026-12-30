#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sakuya {

using i64 = std::int64_t;
using u64 = std::uint64_t;

/** Milliseconds since 1970, the unit of every timestamp in the database. */
i64 nowMs();
void sleepMs(i64 ms);

/** An error a client may see: becomes `{ "error": message }` with this status. */
struct HttpError : std::runtime_error {
  int status;
  HttpError(int status, const std::string& message) : std::runtime_error(message), status(status) {}
};

// One line each, flushed: the desktop app and Docker read them as they come.
void logInfo(std::string_view line);
void logWarn(std::string_view line);
void logError(std::string_view line);

std::string trim(std::string_view s);
bool startsWith(std::string_view s, std::string_view prefix);
bool endsWith(std::string_view s, std::string_view suffix);
bool contains(std::string_view s, std::string_view needle);
std::vector<std::string> split(std::string_view s, char sep);
std::string join(const std::vector<std::string>& parts, std::string_view sep);
std::string replaceAll(std::string s, std::string_view from, std::string_view to);
/** ASCII only: for headers, file extensions and other fixed words. See unicode.hpp for text. */
std::string asciiLower(std::string_view s);

/** JavaScript's Number(text): surrounding space allowed, anything left over is nothing. "" is 0 there; here too. */
std::optional<double> parseNumber(std::string_view s);
/** Digits only, no sign: what a regular expression ^\d+$ accepts. */
std::optional<i64> parseDigits(std::string_view s);

/** "?,?,?" for an IN list of `n`. */
std::string placeholders(std::size_t n);
/** "1,2,3" */
template <class Range>
std::string joinIds(const Range& ids) {
  std::string out;
  out.reserve(ids.size() * 7);
  for (auto id : ids) {
    if (!out.empty()) out += ',';
    out += std::to_string(id);
  }
  return out;
}

std::string base64UrlEncode(std::string_view data);
std::optional<std::string> base64UrlDecode(std::string_view text);
std::string toHex(std::string_view bytes);
/** `n` random bytes from the operating system. */
std::string randomBytes(std::size_t n);
double randomDouble();

std::optional<std::string> getEnv(const char* name);
void setEnv(const char* name, const std::string& value);

/** `s` cut to its last `n` bytes, never in the middle of a character. */
std::string tail(const std::string& s, std::size_t n);

template <class T>
std::vector<std::vector<T>> chunked(const std::vector<T>& items, std::size_t size) {
  std::vector<std::vector<T>> out;
  for (std::size_t i = 0; i < items.size(); i += size)
    out.emplace_back(items.begin() + i, items.begin() + std::min(items.size(), i + size));
  return out;
}

/** Runs on leaving the scope, however that happens. */
class Finally {
 public:
  explicit Finally(std::function<void()> fn) : fn_(std::move(fn)) {}
  ~Finally() {
    if (fn_) fn_();
  }
  Finally(const Finally&) = delete;
  Finally& operator=(const Finally&) = delete;
  void dismiss() { fn_ = nullptr; }

 private:
  std::function<void()> fn_;
};

}  // namespace sakuya
