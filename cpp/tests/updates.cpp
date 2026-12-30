// The desktop app's updates: the states the menu and the page show, reading the feed, and putting a download
// in the place of the running AppImage.
#include "updates.hpp"

#include "core/crypto.hpp"
#include "core/paths.hpp"
#include "feed.hpp"
#include "helpers.hpp"
#include "platform.hpp"

using namespace sakuya;
using namespace sakuya::test;
using namespace sakuya::desktop;

static NoApp noApp(__FILE__);

namespace {

/** Stands in for the release feed: a check answers with whatever the test set up. */
struct FakeSource : UpdateSource {
  std::string version, error, downloadError;
  int checks = 0, installs = 0;
  std::function<void()> whenInstalling;
  void check() override {
    checks++;
    on.checking();
    if (!error.empty()) return on.failed(error);
    if (version.empty()) return on.notAvailable();
    on.available(version);
    for (const double percent : {12.4, 57.8, 100.0}) on.progress(percent);
    if (!downloadError.empty()) return on.failed(downloadError);
    on.downloaded(version);
  }
  void quitAndInstall() override {
    installs++;
    if (whenInstalling) whenInstalling();
  }
};

struct FakeTimers : Timers {
  struct Task {
    i64 at;
    std::function<void()> fn;
  };
  std::map<int, Task> tasks;
  i64 now = 0;
  int last = 0;
  int after(i64 ms, std::function<void()> fn) override {
    tasks[++last] = {now + ms, std::move(fn)};
    return last;
  }
  void cancel(int id) override { tasks.erase(id); }
  void tick(i64 ms) {
    const i64 end = now + ms;
    for (;;) {
      auto next = tasks.end();
      for (auto it = tasks.begin(); it != tasks.end(); ++it)
        if (it->second.at <= end && (next == tasks.end() || it->second.at < next->second.at)) next = it;
      if (next == tasks.end()) break;
      now = next->second.at;
      const auto fn = std::move(next->second.fn);
      tasks.erase(next);
      fn();
    }
    now = end;
  }
};

struct Fixture {
  std::string file = joinPath(makeTempDir("updates", dataDir()), "desktop.json");
  FakeSource source;
  FakeTimers timers;
  std::vector<Json> states;
  std::vector<std::string> lines, order;
  std::string backupError;
  int restarts = 0;
  std::unique_ptr<Updater> updater;

  explicit Fixture(const Json& saved = nullptr) {
    if (!saved.is_null()) writeFile(file, dump(saved));
    start();
  }
  void start() {
    updater = std::make_unique<Updater>(Updater::Options{
        .source = source,
        .timers = timers,
        .currentVersion = "1.7.0",
        .settingsFile = file,
        .log = [this](const std::string& line) { lines.push_back(line); },
        .beforeInstall =
            [this](std::function<void(const std::string&)> done) {
              order.push_back("backup");
              done(backupError);
            },
        .onChange = [this](const Json& state) { states.push_back(state); },
        .afterFailedInstall = [this] { restarts++; },
    });
  }
  Json state(const char* key) const { return updater->state()[key]; }
  Json saved() const { return readDesktopSettings(file); }
  bool logged(const std::string& text) const {
    for (const auto& line : lines)
      if (contains(line, text)) return true;
    return false;
  }
};

}  // namespace

TEST("auto-update is on when desktop.json does not exist yet") {
  Fixture f;
  CHECK_EQ(f.saved(), Json({{"autoUpdate", true}}));
  CHECK_EQ(f.state("autoUpdate"), true);
  CHECK(f.source.installOnQuit);
}

TEST("a newer version reaches ready through checking and downloading") {
  Fixture f;
  f.source.version = "1.8.0";
  f.updater->check();
  Json seen = Json::array();
  for (const auto& s : f.states) seen.push_back({s["status"], s["percent"]});
  CHECK_EQ(seen, Json::parse(R"([["checking",0],["downloading",0],["downloading",12],["downloading",58],["downloading",100],["ready",100]])"));
  CHECK_EQ(f.state("version"), "1.8.0");
  CHECK_EQ(f.saved()["pendingVersion"], "1.8.0");
}

TEST("no newer version leaves it idle with the check time recorded") {
  Fixture f;
  f.updater->check();
  CHECK_EQ(f.state("status"), "idle");
  CHECK(f.state("checkedAt").is_number());
}

TEST("with auto-update off it never checks on its own, but a manual check still runs") {
  Fixture f({{"autoUpdate", false}});
  f.source.version = "1.8.0";
  f.updater->start();
  f.timers.tick(7 * 60 * 60 * 1000);
  f.updater->check();
  CHECK_EQ(f.source.checks, 0);
  CHECK(!f.source.installOnQuit);
  f.updater->check(true);
  CHECK_EQ(f.source.checks, 1);
  CHECK_EQ(f.state("status"), "ready");
}

TEST("with auto-update on it checks 10 s after launch and every 6 hours") {
  Fixture f;
  f.updater->start();
  f.timers.tick(9'000);
  CHECK_EQ(f.source.checks, 0);
  f.timers.tick(1'000);
  CHECK_EQ(f.source.checks, 1);
  f.timers.tick(6 * 60 * 60 * 1000);
  CHECK_EQ(f.source.checks, 2);
  f.timers.tick(6 * 60 * 60 * 1000);
  CHECK_EQ(f.source.checks, 3);
  f.updater->stop();
  CHECK(f.timers.tasks.empty());
}

TEST("turning auto-update off is saved and stops install on quit") {
  Fixture f;
  f.updater->start();
  f.updater->setAutoUpdate(false);
  CHECK_EQ(f.saved()["autoUpdate"], false);
  CHECK(!f.source.installOnQuit);
  CHECK_EQ(f.state("autoUpdate"), false);
  CHECK(f.timers.tasks.empty());
}

TEST("a failed download ends in error with the reason logged, and a later check can retry") {
  Fixture f;
  f.source.version = "1.8.0";
  f.source.downloadError = "sha512 checksum mismatch";
  f.updater->check();
  CHECK_EQ(f.state("status"), "error");
  CHECK_EQ(f.state("error"), "sha512 checksum mismatch");
  CHECK(f.logged("[updates] sha512 checksum mismatch"));
  CHECK(!f.saved().contains("pendingVersion"));
  f.source.downloadError.clear();
  f.updater->check();
  CHECK_EQ(f.source.checks, 2);
  CHECK_EQ(f.state("status"), "ready");
}

TEST("an offline feed is an error state, with the first line of what went wrong") {
  Fixture f;
  f.source.error = "could not resolve host\nmore";
  f.updater->check();
  CHECK_EQ(f.state("status"), "error");
  CHECK_EQ(f.state("error"), "could not resolve host");
}

TEST("restart to update runs the backup step first, then quits and installs") {
  Fixture f;
  f.source.version = "1.8.0";
  f.source.whenInstalling = [&] { f.order.push_back("install"); };
  f.updater->install();  // nothing downloaded yet
  CHECK_EQ(f.source.installs, 0);
  f.updater->check();
  f.updater->install();
  CHECK_EQ(Json(f.order), Json({"backup", "install"}));
  CHECK_EQ(f.states.back()["status"], "installing");
}

TEST("a failing backup step does not block the update") {
  Fixture f;
  f.source.version = "1.8.0";
  f.backupError = "server unreachable";
  f.updater->check();
  f.updater->install();
  CHECK_EQ(f.source.installs, 1);
  CHECK(f.logged("server unreachable"));
}

TEST("an install that fails brings the server back and reports the error, whether it throws or says so") {
  for (const bool throws : {true, false}) {
    Fixture f;
    f.source.version = "1.8.0";
    f.source.whenInstalling = [&] {
      if (throws) throw std::runtime_error("read-only file system");
      f.source.on.failed("read-only file system");
    };
    f.updater->check();
    f.updater->install();
    CHECK_EQ(f.restarts, 1);
    CHECK_EQ(f.state("status"), "error");
    CHECK_EQ(f.state("error"), "read-only file system");
  }
}

TEST("the next start on the downloaded version reports it was updated, once") {
  Fixture f({{"autoUpdate", true}, {"pendingVersion", "1.7.0"}});
  CHECK_EQ(f.state("justUpdated"), "1.7.0");
  CHECK(!f.saved().contains("pendingVersion"));
  f.updater->dismissUpdated();
  CHECK_EQ(f.state("justUpdated"), nullptr);
  f.start();
  CHECK_EQ(f.state("justUpdated"), nullptr);
}

TEST("a start on another version than the one downloaded does not claim an update") {
  Fixture f({{"autoUpdate", true}, {"pendingVersion", "1.9.0"}});
  CHECK_EQ(f.state("justUpdated"), nullptr);
  CHECK(!f.saved().contains("pendingVersion"));
}

// --- The feed ---

TEST("versions compare by number") {
  CHECK(isNewer("1.10.0", "1.9.2"));
  CHECK(isNewer("2.0.0", "1.99.99"));
  CHECK(!isNewer("1.9.2", "1.9.2"));
  CHECK(!isNewer("1.9.1", "1.9.2"));
  CHECK(!isNewer("1.9.3-beta", "1.9.2"));
}

TEST("reads the feed electron-builder writes, and refuses one that names a path") {
  const std::string feed =
      "version: 1.9.2\nfiles:\n  - url: Sakuya-1.9.2-linux-x86_64.AppImage\n    sha512: inner==\n    size: 253\n    blockMapSize: 9\n"
      "path: Sakuya-1.9.2-linux-x86_64.AppImage\nsha512: outer==\nreleaseDate: '2026-12-25T00:00:00.000Z'\n";
  const Release r = parseFeed(feed);
  CHECK_EQ(r.version, "1.9.2");
  CHECK_EQ(r.file, "Sakuya-1.9.2-linux-x86_64.AppImage");
  CHECK_EQ(r.sha512, "outer==");
  CHECK_EQ(r.size, 253);
  CHECK_THROWS(parseFeed("not a feed"), "can't be read");
  CHECK_THROWS(parseFeed(replaceAll(feed, "path: ", "path: ../")), "unsafe");
  CHECK_THROWS(parseFeed(replaceAll(feed, "path: Sakuya", "path: C:\\Sakuya")), "unsafe");
}

TEST("sha512 matches the published examples, however the data is cut up") {
  auto hex = [](const std::string& text, std::size_t piece) {
    Sha512 hash;
    for (std::size_t at = 0; at < text.size(); at += piece) hash.update(std::string_view(text).substr(at, piece));
    return toHex(hash.digest());
  };
  CHECK_EQ(hex("abc", 3),
           "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
  const std::string two =
      "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
  for (const std::size_t piece : {1, 7, 111, 112})
    CHECK_EQ(hex(two, piece),
             "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");
}

#ifdef __linux__
#include <sys/stat.h>

namespace {
/** A feed in a folder, which curl reads with file://. */
std::string makeFeed(const std::string& name, const std::string& content, const std::string& version) {
  const std::string dir = makeTempDir("feed", dataDir());
  writeFile(joinPath(dir, name), content);
  Sha512 hash;
  hash.update(content);
  std::string sum = replaceAll(replaceAll(base64UrlEncode(hash.digest()), "-", "+"), "_", "/");
  while (sum.size() % 4) sum += '=';
  writeFile(joinPath(dir, feedFile()),
            "version: " + version + "\nfiles:\n  - url: " + name + "\n    sha512: " + sum + "\n    size: " + std::to_string(content.size()) +
                "\npath: " + name + "\nsha512: " + sum + "\n");
  return dir;
}

struct RealFeed {
  std::unique_ptr<Shell> shell;
  std::vector<std::string> events;
  bool quit = false;
  std::unique_ptr<ReleaseFeed> feed;
  explicit RealFeed(const std::string& dir);
  void check() {
    feed->check();
    shell->run();
  }
};
}  // namespace

#include "headless.hpp"

RealFeed::RealFeed(const std::string& dir) : shell(std::make_unique<HeadlessShell>(Shell::Options{})) {
  feed = std::make_unique<ReleaseFeed>(ReleaseFeed::Options{.url = "file://" + dir,
                                                            .currentVersion = "1.7.0",
                                                            .downloadDir = joinPath(dir, "download"),
                                                            .log = [](const std::string&) {},
                                                            .post = [this](std::function<void()> fn) { shell->post(std::move(fn)); },
                                                            .quit = [this] { quit = true; }});
  feed->on.checking = [this] { events.push_back("checking"); };
  feed->on.available = [this](const std::string& v) { events.push_back("available " + v); };
  feed->on.progress = [](double) {};
  feed->on.notAvailable = [this] {
    events.push_back("not available");
    shell->quit();
  };
  feed->on.downloaded = [this](const std::string& v) {
    events.push_back("downloaded " + v);
    shell->quit();
  };
  feed->on.failed = [this](const std::string& m) {
    events.push_back("failed " + m);
    shell->quit();
  };
}

TEST("downloads a newer release, checks it, puts it in the place of the AppImage and starts it") {
  const std::string marker = joinPath(dataDir(), "started");
  const std::string script = "#!/bin/sh\necho \"$APPIMAGE_SILENT_INSTALL\" > '" + marker + "'\n";
  for (const std::string name : {"Sakuya-1.7.0-linux-x86_64.AppImage", "sakuya"}) {
    const std::string apps = makeTempDir("apps", dataDir()), current = joinPath(apps, name);
    writeFile(current, "old");
    setEnv("APPIMAGE", current);
    removeAll(marker);
    RealFeed f(makeFeed("Sakuya-1.8.0-linux-x86_64.AppImage", script, "1.8.0"));
    f.check();
    CHECK_EQ(Json(f.events), Json({"checking", "available 1.8.0", "downloaded 1.8.0"}));
    f.feed->quitAndInstall();
    CHECK(f.quit);
    // One named after its version takes the new name; a renamed one keeps its own.
    const std::string now = joinPath(apps, name == "sakuya" ? name : "Sakuya-1.8.0-linux-x86_64.AppImage");
    CHECK_EQ(readFile(now), script);
    CHECK_EQ(listDir(apps).size(), 1);
    CHECK(statFile(now)->mode & 0100);
    waitUntil([&] { return exists(marker) && trim(readFile(marker)) == "true"; });
  }
}

TEST("a damaged download is refused, an older release is no update, and a missing feed is an error") {
  const std::string dir = makeFeed("Sakuya-1.8.0-linux-x86_64.AppImage", "new", "1.8.0");
  writeFile(joinPath(dir, "Sakuya-1.8.0-linux-x86_64.AppImage"), "bad");
  RealFeed damaged(dir);
  damaged.check();
  CHECK(contains(damaged.events.back(), "checksum mismatch"));
  CHECK_EQ(listDir(joinPath(dir, "download")).size(), 0);

  RealFeed older(makeFeed("Sakuya-1.6.0-linux-x86_64.AppImage", "old", "1.6.0"));
  older.check();
  CHECK_EQ(older.events.back(), "not available");

  RealFeed missing(joinPath(dataDir(), "nowhere"));
  missing.check();
  CHECK(startsWith(missing.events.back(), "failed "));
}

TEST("outside an AppImage nothing is replaced, and the update stays for a next try") {
  setEnv("APPIMAGE", "");
  RealFeed f(makeFeed("Sakuya-1.8.0-linux-x86_64.AppImage", "new", "1.8.0"));
  f.check();
  CHECK_THROWS(f.feed->quitAndInstall(), "not running from an AppImage");
  CHECK(!f.quit);
}
#endif
