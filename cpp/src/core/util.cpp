#include "core/util.hpp"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <xlocale.h>
#endif

namespace sakuya {

i64 nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

void sleepMs(i64 ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static void writeLine(FILE* to, std::string_view line) {
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  std::fwrite(line.data(), 1, line.size(), to);
  std::fputc('\n', to);
  std::fflush(to);
}
void logInfo(std::string_view line) { writeLine(stdout, line); }
void logWarn(std::string_view line) { writeLine(stderr, line); }
void logError(std::string_view line) { writeLine(stderr, line); }

// What JavaScript's trim() removes, so a stored value compares the same.
static std::size_t spaceAt(std::string_view s) {
  if (s.empty()) return 0;
  const auto c = static_cast<unsigned char>(s[0]);
  if (c == ' ' || (c >= '\t' && c <= '\r')) return 1;
  if (startsWith(s, "\xC2\xA0")) return 2;
  if (startsWith(s, "\xE3\x80\x80") || startsWith(s, "\xEF\xBB\xBF") || startsWith(s, "\xE2\x80\xA8") ||
      startsWith(s, "\xE2\x80\xA9") || startsWith(s, "\xE2\x80\xAF") || startsWith(s, "\xE2\x81\x9F"))
    return 3;
  if (s.size() >= 3 && startsWith(s, "\xE2\x80") && static_cast<unsigned char>(s[2]) <= 0x8A) return 3;
  return 0;
}

std::string trim(std::string_view s) {
  while (auto n = spaceAt(s)) s.remove_prefix(n);
  for (;;) {
    std::size_t cut = 0;
    for (std::size_t n = 1; n <= 3 && n <= s.size(); n++)
      if (spaceAt(s.substr(s.size() - n)) == n) cut = n;
    if (!cut) return std::string(s);
    s.remove_suffix(cut);
  }
}

bool startsWith(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }
bool endsWith(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}
bool contains(std::string_view s, std::string_view needle) { return s.find(needle) != std::string_view::npos; }

std::vector<std::string> split(std::string_view s, char sep) {
  std::vector<std::string> out;
  std::size_t from = 0;
  for (;;) {
    const auto at = s.find(sep, from);
    out.emplace_back(s.substr(from, at == std::string_view::npos ? at : at - from));
    if (at == std::string_view::npos) return out;
    from = at + 1;
  }
}

std::string join(const std::vector<std::string>& parts, std::string_view sep) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); i++) {
    if (i) out += sep;
    out += parts[i];
  }
  return out;
}

std::string replaceAll(std::string s, std::string_view from, std::string_view to) {
  if (from.empty()) return s;
  for (std::size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
  return s;
}

std::string asciiLower(std::string_view s) {
  std::string out(s);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return out;
}

std::optional<double> parseNumber(std::string_view raw) {
  const std::string s = trim(raw);
  if (s.empty()) return 0.0;
  if (s == "Infinity" || s == "+Infinity") return HUGE_VAL;
  if (s == "-Infinity") return -HUGE_VAL;
  const char* from = s.data();
  const char* end = from + s.size();
  if (*from == '+') from++;
  if (from == end || !((*from >= '0' && *from <= '9') || *from == '.' || (*from == '-' && s.size() > 1))) return std::nullopt;
  double value = 0;
#ifdef __APPLE__
  // Its library has no from_chars for these. Without a locale strtod reads the same, and hexadecimal too.
  if (s.find_first_of("xX") != std::string::npos) return std::nullopt;
  char* ptr = nullptr;
  value = strtod_l(from, &ptr, nullptr);
  const std::errc ec = ptr == from ? std::errc::invalid_argument : std::errc();
#else
  const auto [ptr, ec] = std::from_chars(from, end, value);
#endif
  if (ptr != end || ec == std::errc::invalid_argument || std::isnan(value)) return std::nullopt;
  return value;
}

std::optional<i64> parseDigits(std::string_view s) {
  if (s.empty() || s.find_first_not_of("0123456789") != std::string_view::npos) return std::nullopt;
  i64 value = 0;
  const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc()) return std::nullopt;
  return value;
}

std::string placeholders(std::size_t n) {
  std::string out;
  out.reserve(n * 2);
  for (std::size_t i = 0; i < n; i++) out += i ? ",?" : "?";
  return out;
}

static constexpr char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string base64UrlEncode(std::string_view data) {
  std::string out;
  std::uint32_t buf = 0;
  int bits = 0;
  for (unsigned char c : data) {
    buf = buf << 8 | c;
    for (bits += 8; bits >= 6; bits -= 6) out += B64[buf >> (bits - 6) & 63];
  }
  if (bits) out += B64[buf << (6 - bits) & 63];
  return out;
}

std::optional<std::string> base64UrlDecode(std::string_view text) {
  std::string out;
  std::uint32_t buf = 0;
  int bits = 0;
  for (char c : text) {
    if (c == '=') break;
    if (c == '+') c = '-';
    if (c == '/') c = '_';
    const char* at = c ? std::strchr(B64, c) : nullptr;
    if (!at) return std::nullopt;
    buf = buf << 6 | static_cast<std::uint32_t>(at - B64);
    if ((bits += 6) >= 8) out += static_cast<char>(buf >> (bits -= 8) & 255);
  }
  return out;
}

std::string toHex(std::string_view bytes) {
  static constexpr char DIGITS[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (unsigned char c : bytes) {
    out += DIGITS[c >> 4];
    out += DIGITS[c & 15];
  }
  return out;
}

std::string randomBytes(std::size_t n) {
  static thread_local std::random_device device;
  std::string out;
  while (out.size() < n) {
    const auto word = device();
    out.append(reinterpret_cast<const char*>(&word), std::min(sizeof word, n - out.size()));
  }
  return out;
}

double randomDouble() {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  return std::uniform_real_distribution<double>(0, 1)(rng);
}

std::optional<std::string> getEnv(const char* name) {
#ifdef _WIN32
  std::wstring wide(name, name + std::strlen(name));
  const DWORD size = GetEnvironmentVariableW(wide.c_str(), nullptr, 0);
  if (!size) return std::nullopt;
  std::wstring value(size, L'\0');
  value.resize(GetEnvironmentVariableW(wide.c_str(), value.data(), size));
  std::string out(WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), nullptr, 0, nullptr, nullptr), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), out.data(), int(out.size()), nullptr, nullptr);
  return out;
#else
  const char* value = std::getenv(name);
  return value ? std::optional<std::string>(value) : std::nullopt;
#endif
}

void setEnv(const char* name, const std::string& value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

std::string tail(const std::string& s, std::size_t n) {
  if (s.size() <= n) return s;
  std::size_t from = s.size() - n;
  while (from < s.size() && (static_cast<unsigned char>(s[from]) & 0xC0) == 0x80) from++;
  return s.substr(from);
}

}  // namespace sakuya
