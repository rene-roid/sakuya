#pragma once
#include <functional>
#include <optional>
#include <string>

#include "core/json.hpp"
#include "core/util.hpp"

namespace sakuya::desktop {

/**
 * Where updates come from: the release feed (feed.hpp), or a fake one in the tests. It calls back on the
 * main thread, in this order: `checking`, then `notAvailable`, or `available`, `progress`… and `downloaded`.
 * `failed` can come at any point and ends it.
 */
class UpdateSource {
 public:
  struct Events {
    std::function<void()> checking;
    std::function<void(const std::string& version)> available;
    std::function<void()> notAvailable;
    std::function<void(double percent)> progress;
    std::function<void(const std::string& version)> downloaded;
    std::function<void(const std::string& message)> failed;
  };
  virtual ~UpdateSource() = default;
  virtual void check() = 0;
  /** Install what was downloaded, quit, and start the new version. Throws, or calls `failed`, when it can't. */
  virtual void quitAndInstall() = 0;

  Events on;
  /** Install a downloaded update when the user quits. */
  bool installOnQuit = false;
};

struct Timers {
  virtual ~Timers() = default;
  /** Calls `fn` once, on the main thread. Never 0. */
  virtual int after(i64 ms, std::function<void()> fn) = 0;
  virtual void cancel(int id) = 0;
};

/** desktop.json. Automatic updates are on until it says otherwise. */
Json readDesktopSettings(const std::string& file);

/**
 * The update state the tray menu and the page show:
 *
 *   idle ──check──▶ checking ──available──▶ downloading ──downloaded──▶ ready ──install──▶ installing
 *                      │                         │
 *                      └──not available / error──┴──▶ idle (up to date) or error
 *
 * Everything runs on the main thread. The settings live in ~/.sakuya/desktop.json next to the server's own.
 */
class Updater {
 public:
  struct Options {
    UpdateSource& source;
    Timers& timers;
    std::string currentVersion;
    std::string settingsFile;
    std::function<void(const std::string& line)> log;
    /** Backs up and stops the server, then calls `done`, with what went wrong if anything did. */
    std::function<void(std::function<void(const std::string& error)> done)> beforeInstall;
    std::function<void(const Json& state)> onChange;
    /** Undoes `beforeInstall` when the install did not end the app. */
    std::function<void()> afterFailedInstall = [] {};
  };
  explicit Updater(Options options);

  void start();
  void stop();
  /** A manual check runs even with automatic updates off: the user asked for it. */
  void check(bool manual = false);
  void install();
  void setAutoUpdate(bool on);
  void dismissUpdated();
  const Json& state() const { return state_; }

 private:
  std::string status() const { return state_["status"].get<std::string>(); }
  void set(const Json& patch);
  void installFailed(const std::string& message);
  void checkEverySixHours();

  Options o_;
  Json settings_;
  Json state_;
  int firstCheck_ = 0, timer_ = 0;
};

}  // namespace sakuya::desktop
