#pragma once
#include <functional>
#include <string>

#include "updates.hpp"

namespace sakuya::desktop {

/** The part of latest-linux.yml / latest.yml we need: electron-builder's format, which older versions read. */
struct Release {
  std::string version;
  std::string file;
  std::string sha512;
  i64 size = 0;
};
/** Throws when something is missing, or when the file name is a path. */
Release parseFeed(const std::string& text);

/** Whether `version` is later than `than`. Both like 1.9.2; one that isn't is never newer. */
bool isNewer(const std::string& version, const std::string& than);

/** The releases on GitHub, or a feed at another address, fetched with curl. */
class ReleaseFeed : public UpdateSource {
 public:
  struct Options {
    /** The folder with the feed file and what it names; "" is this project's releases. */
    std::string url;
    std::string currentVersion;
    /** Holds the download until it is installed. Emptied before each. */
    std::string downloadDir;
    std::function<void(const std::string& line)> log;
    /** Runs on the main thread. */
    std::function<void(std::function<void()>)> post;
    std::function<void()> quit;
  };
  explicit ReleaseFeed(Options options) : o_(std::move(options)) {}

  void check() override;
  void quitAndInstall() override;
  /** As the app quits: install what is waiting, if that is wanted. */
  void quitting();

 private:
  Release fetchRelease();
  std::string download(const Release& release);

  Options o_;
  /** The verified file. */
  std::string ready_;
};

}  // namespace sakuya::desktop
