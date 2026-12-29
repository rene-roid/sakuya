// A guard too: GCC forgets the pragma for a header inside a precompiled one that has another date.
#pragma once
#ifndef SAKUYA_TEST_HPP
#define SAKUYA_TEST_HPP
// A small test runner. Every file in tests/ is a suite and runs in a process and data folder of its own,
// since the server keeps its database and caches in globals:
//
//   sakuya_tests                     every suite, a few at a time
//   sakuya_tests trash uploads       these suites
//   sakuya_tests trash "restore"     the tests in one suite whose name contains the text
//
// Tests in a suite run in the order written and share its data folder. They do not hold the app lock.
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
// Its headers turn both words into nothing. Included here, no later include can bring them back.
#include <winsock2.h>
#include <windows.h>
#undef near
#undef far
#endif

#include "app/server.hpp"
#include "core/db.hpp"
#include "core/image.hpp"
#include "core/json.hpp"
#include "core/lock.hpp"
#include "core/util.hpp"

namespace sakuya::test {

struct Register {
  Register(const char* file, const char* name, void (*fn)());
};
/** Settings for the suite's sakuya.config.json, merged over the test ones; and environment. Runs first. */
struct Setup {
  Setup(const char* file, std::function<void(Json& config)> fn);
};
/** The suite does not open the app: it tests what runs before that. */
struct NoApp {
  explicit NoApp(const char* file);
};

struct Failure {
  std::string message;
};
[[noreturn]] void fail(const char* file, int line, const std::string& message);

inline std::string show(const Json& value) { return dump(value); }

/** The suite's data folder. */
const std::string& dataDir();

struct Reply {
  int status = 0;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string header(std::string_view name) const;
  /** Fails the test when it isn't JSON. */
  Json json() const;
};

/** A running server with the routes given, on a port of its own. One per suite, as a function's static. */
class Api {
 public:
  explicit Api(const std::vector<void (*)(Router&)>& routes);
  ~Api();
  int port() const { return port_; }
  std::string url(const std::string& path) const;
  using Headers = std::vector<std::pair<std::string, std::string>>;
  Reply get(const std::string& path, const Headers& headers = {});
  /** `body` null sends none. */
  Reply send(const std::string& method, const std::string& path, const Json& body = nullptr, const Headers& headers = {});
  Reply sendRaw(const std::string& method, const std::string& path, const std::string& contentType, const std::string& body,
                const Headers& headers = {});

 private:
  Server server_;
  int port_ = 0;
  struct Thread;
  std::unique_ptr<Thread> thread_;
};

/** The job's row once it is done or failed. */
Json waitForJob(i64 id, i64 timeoutMs = 30'000);
/** Polls, without the lock between tries, and fails after `timeoutMs`. `ready` runs holding the lock. */
void waitUntil(const std::function<bool()>& ready, i64 timeoutMs = 10'000);

/** A one-colour picture as PNG, "#rrggbb". */
std::string pngOf(int width, int height, const std::string& colour);
/** ffmpeg makes it: a test pattern of `seconds`. False when there is no ffmpeg. */
bool makeVideo(const std::string& path, double seconds, const std::vector<std::string>& extraArgs = {});

/** Runs a query holding the lock. The first column of the first row, or null. */
template <class... Args>
Json sqlOne(const std::string& sql, const Args&... args);
/** Every row, as objects. */
template <class... Args>
Json sqlAll(const std::string& sql, const Args&... args);
/** Runs a statement; the last inserted id. */
template <class... Args>
i64 sqlRun(const std::string& sql, const Args&... args);

}  // namespace sakuya::test

#include "app/database.hpp"

namespace sakuya::test {
template <class... Args>
Json sqlOne(const std::string& sql, const Args&... args) {
  Locked lock;
  auto c = db().query(sql, args...);
  return c.next() ? c.json(0) : Json();
}
template <class... Args>
Json sqlAll(const std::string& sql, const Args&... args) {
  Locked lock;
  return db().rows(sql, args...);
}
template <class... Args>
i64 sqlRun(const std::string& sql, const Args&... args) {
  Locked lock;
  db().run(sql, args...);
  return db().lastId();
}
}  // namespace sakuya::test

#define SAKUYA_CAT2(a, b) a##b
#define SAKUYA_CAT(a, b) SAKUYA_CAT2(a, b)
#define TEST(name)                                                                                              \
  static void SAKUYA_CAT(test_, __LINE__)();                                                                    \
  static const sakuya::test::Register SAKUYA_CAT(reg_, __LINE__)(__FILE__, name, SAKUYA_CAT(test_, __LINE__)); \
  static void SAKUYA_CAT(test_, __LINE__)()
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) sakuya::test::fail(__FILE__, __LINE__, "not true: " #cond); \
  } while (0)
/** Compares as JSON, so numbers, strings, lists and objects all print when they differ. */
#define CHECK_EQ(actual, expected)                                                                                                   \
  do {                                                                                                                               \
    const sakuya::Json actual_(actual), expected_(expected);                                                                         \
    if (!(actual_ == expected_))                                                                                                     \
      sakuya::test::fail(__FILE__, __LINE__, std::string(#actual) + "\n      is       " + sakuya::test::show(actual_) + "\n      expected " + \
                                                 sakuya::test::show(expected_));                                                     \
  } while (0)
#define CHECK_THROWS(expr, text)                                                                                       \
  do {                                                                                                                 \
    std::optional<std::string> thrown_;                                                                                \
    try {                                                                                                              \
      (void)(expr);                                                                                                    \
    } catch (const std::exception& err) {                                                                              \
      thrown_ = err.what();                                                                                            \
    }                                                                                                                  \
    if (!thrown_) sakuya::test::fail(__FILE__, __LINE__, "did not throw: " #expr);                                     \
    if (!sakuya::contains(*thrown_, text)) sakuya::test::fail(__FILE__, __LINE__, "threw \"" + *thrown_ + "\", expected \"" text "\""); \
  } while (0)
#endif
