/**
 * The desktop app: runs the server that lies next to it, shows the web UI in a window, and keeps running in
 * the tray when the window is closed. The page draws the window's title bar, and has the tray's menu in it.
 *
 *   --browser           open the browser instead of the window
 *   --server, --hidden  open nothing: only the server and the tray icon
 */
#include <httplib.h>

#include <csignal>
#include <cstdio>
#include <mutex>
#include <thread>

#include "core/paths.hpp"
#include "core/process.hpp"
#include "feed.hpp"
#include "platform.hpp"

#ifndef _WIN32
#include <pthread.h>
#endif

using namespace sakuya;
using namespace sakuya::desktop;

namespace {

/** What the page sees as window.sakuyaDesktop; apps/web/src/lib/desktop.ts describes it. */
constexpr const char* PAGE_SCRIPT = R"js((() => {
  if (window.top !== window) return;
  const post = window.chrome?.webview
    ? (text) => window.chrome.webview.postMessage(text)
    : (text) => window.webkit.messageHandlers.sakuya.postMessage(text);
  const waiting = new Map(), listeners = new Set(), frameListeners = new Set();
  let last = 0;
  const call = (name, value = null) => new Promise((resolve) => {
    waiting.set(++last, resolve);
    post(JSON.stringify({ id: last, call: name, value }));
  });
  Object.defineProperty(window, '__sakuyaDesktop', { value: {
    reply(id, value) { waiting.get(id)?.(value); waiting.delete(id); },
    changed(state) { for (const listener of listeners) listener(state); },
    framed(state) { for (const listener of frameListeners) listener(state); },
  } });
  Object.defineProperty(window, 'sakuyaDesktop', { value: { frame: {
    getState: () => call('frame'),
    onState(callback) { frameListeners.add(callback); return () => frameListeners.delete(callback); },
    minimize: () => call('minimize'),
    toggleMaximize: () => call('maximize'),
    close: () => call('close'),
    drag: () => call('drag'),
    resizeTop: () => call('resizeTop'),
    menu: () => call('menu'),
    choose: (label) => call('choose', label),
  }, updates: {
    getState: () => call('state'),
    onState(callback) { listeners.add(callback); return () => listeners.delete(callback); },
    check: () => call('check'),
    install: () => call('install'),
    setAutoUpdate: (on) => call('auto', !!on),
    dismissUpdated: () => call('dismiss'),
  } } });
})();)js";

/** ~/.sakuya/desktop.log: our own lines and all the server prints. */
class Log {
 public:
  explicit Log(const std::string& file) {
    if (const auto stat = statFile(file); stat && stat->size > 5'000'000) renameFile(file, file + ".1");
    file_.open(P(file), std::ios::app | std::ios::binary);
  }
  void raw(std::string_view text) {
    std::lock_guard guard(mutex_);
    file_ << text << std::flush;
  }
  void line(const std::string& text) {
    const std::time_t now = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ ", std::gmtime(&now));
    raw(stamp + text + "\n");
  }

 private:
  std::mutex mutex_;
  std::ofstream file_;
};

/** What opens once the server is up. */
enum class Start { Window, Browser, Hidden };

/** Everything here runs on the main thread, except where a thread is started. */
class Desktop {
 public:
  Desktop(const std::string& dataDir, Start start)
      : dataDir_(dataDir), log_(joinPath(dataDir, "desktop.log")), logFile_(joinPath(dataDir, "desktop.log")), start_(start) {
    shell_ = Shell::create({.title = "Sakuya",
                            .icon = joinPath(dirname(executablePath()), "icon.png"),
                            .storageDir = joinPath(dataDir, "webview"),
                            .pageScript = PAGE_SCRIPT,
                            .log = [this](const std::string& line) { log_.line(line); },
                            .onPageMessage = [this](const std::string& message) { onPageMessage(message); },
                            .onWindowState = [this](WindowState state) { shell_->runInPage("window.__sakuyaDesktop?.framed(" + dump(frame(state)) + ")"); },
                            .onOpen = [this](bool browser) { open(browser ? Start::Browser : Start::Window); },
                            .onStop = [this] { quit(); }});
  }

  void run() {
    // A new release can be a new AppImage file; point the login entry at the one running now.
    if (startsAtLogin()) setStartAtLogin(true);
    startUpdater();
    refreshMenu();
    startServer();
    shell_->run();
    stopServer();
    if (feed_) feed_->quitting();
  }

  /** From any thread. */
  void stop() {
    shell_->post([this] { quit(); });
  }

 private:
  void quit() {
    quitting_ = true;
    shell_->quit();
  }

  void open(Start what) {
    if (url_.empty()) start_ = what;  // still starting; opens once the server is up
    else if (what == Start::Window) shell_->show(url_);
    else if (what == Start::Browser) openInBrowser(url_);
  }

  // --- Menu ---

  MenuItem updateItem() {
    const Json& state = updater_->state();
    const auto status = state["status"].get<std::string>();
    if (status == "ready")
      return {.label = "Restart to Update (" + state["version"].get<std::string>() + ")", .click = [this] { updater_->install(); }};
    if (status == "downloading") return {.label = "Downloading Update… " + dump(state["percent"]) + "%", .enabled = false};
    if (status == "installing") return {.label = "Installing Update…", .enabled = false};
    if (status == "checking") return {.label = "Checking for Updates…", .enabled = false};
    return {.label = "Check for Updates", .click = [this] { updater_->check(true); }};
  }

  void refreshMenu() {
    const bool atLogin = startsAtLogin();
    menu_ = {
        {.label = "Sakuya " SAKUYA_VERSION, .enabled = false},
        {.label = "Open Sakuya", .click = [this] { open(Start::Window); }, .trayOnly = true},
        {.label = "Open in Browser", .click = [this] { openInBrowser(url_); }, .enabled = !url_.empty()},
        MenuItem::separator(),
        {.label = "Start at Login",
         .click =
             [this, atLogin] {
               setStartAtLogin(!atLogin);
               refreshMenu();
             },
         .checked = atLogin},
        MenuItem::separator(),
    };
    if (updater_) {
      const bool automatic = updater_->state()["autoUpdate"].get<bool>();
      menu_.push_back(updateItem());
      menu_.push_back({.label = "Update Automatically", .click = [this, automatic] { updater_->setAutoUpdate(!automatic); }, .checked = automatic});
      menu_.push_back(MenuItem::separator());
    }
    menu_.push_back({.label = "Quit Sakuya", .click = [this] { quit(); }});
    shell_->setMenu(menu_);
  }

  // --- Server ---

  void startServer() {
    const std::string dir = dirname(executablePath());
    std::string program;
    // Not "sakuya" on Windows, where that is the same file as our own Sakuya.exe.
    for (const char* name : {"sakuya-server", "sakuya"})
      if (const std::string file = joinPath(dir, OS == Os::Windows ? std::string(name) + ".exe" : name); exists(file) && program.empty()) program = file;
    try {
      if (program.empty()) throw std::runtime_error("There is no Sakuya server in " + dir);
      server_ = Child::spawn(program, {},
                             {.mergeStderr = true,
                              .cwd = dataDir_,
                              .env = {{"SAKUYA_CONFIG", joinPath(dataDir_, "sakuya.config.json")},
                                      {"SAKUYA_DESKTOP", "1"},
                                      {"SAKUYA_DESKTOP_TOKEN", token_}}});
    } catch (const std::exception& err) {
      return serverStopped(err.what());
    }
    std::thread([this, server = server_] {
      LineReader lines([this](const std::string& line) {
        const auto at = line.find("listening on http://");
        if (at == std::string::npos) return;
        const std::string url = line.substr(at + 13, line.find_first_of(" \r", at + 13) - at - 13);
        shell_->post([this, url] { serverReady(url); });
      });
      for (std::string piece; !(piece = server->readOut()).empty();) {
        log_.raw(piece);
        lines.feed(piece);
      }
      const int code = server->wait();
      shell_->post([this, server, code] {
        if (server == server_ && !stopping_) serverStopped("The Sakuya server exited (code " + std::to_string(code) + ").");
      });
    }).detach();
  }

  void serverReady(const std::string& url) {
    if (!url_.empty()) return;
    url_ = url;
    refreshMenu();
    shell_->reload(url);
    open(std::exchange(start_, Start::Hidden));
  }

  void serverStopped(const std::string& why) {
    if (quitting_) return;
    log_.line("[desktop] " + why);
    shell_->showError("Sakuya stopped", why + " Details are in " + logFile_);
    quit();
  }

  void stopServer() {
    if (!server_) return;
    stopping_ = true;
    server_->kill();
    for (const i64 deadline = nowMs() + 10'000; server_->running(); sleepMs(50))
      if (nowMs() > deadline) return server_->kill(true);
  }

  // --- Updates ---

  /** Back up the database through the server, and wait for that. On a thread of its own. */
  void backUp(const std::string& url) {
    if (url.empty()) throw std::runtime_error("the server is not running");
    httplib::Client client(url);
    client.set_read_timeout(10);
    client.set_decompress(false);
    // Lets us in when the server asks for a password; it never leaves this machine.
    const httplib::Headers headers = {{"X-Sakuya-Desktop-Token", token_}};
    auto answer = [](const char* path, const httplib::Result& res) {
      if (!res) throw std::runtime_error(std::string(path) + ": " + httplib::to_string(res.error()));
      if (res->status / 100 != 2) throw std::runtime_error(std::string(path) + " answered " + std::to_string(res->status));
      return Json::parse(res->body);
    };
    const Json id = answer("/api/backups", client.Post("/api/backups", headers))["id"];
    for (const i64 deadline = nowMs() + 120'000;; sleepMs(250)) {
      for (const auto& job : answer("/api/jobs", client.Get("/api/jobs", headers)))
        if (job["id"] == id && (job["status"] == "done" || job["status"] == "error"))
          return log_.line("[updates] pre-update backup " + job["status"].get<std::string>() + ": " + dump(job["log"]));
      if (nowMs() > deadline) throw std::runtime_error("the backup did not finish in 2 minutes");
    }
  }

  void startUpdater() {
    const auto own = getEnv("SAKUYA_UPDATE_FEED");  // for trying a release before it is published
    if (!own && !canUpdate()) return;
    feed_ = std::make_unique<ReleaseFeed>(ReleaseFeed::Options{.url = own.value_or(""),
                                                               .currentVersion = SAKUYA_VERSION,
                                                               .downloadDir = joinPath(dataDir_, "updates"),
                                                               .log = [this](const std::string& line) { log_.line(line); },
                                                               .post = [this](std::function<void()> fn) { shell_->post(std::move(fn)); },
                                                               .quit = [this] { quit(); }});
    updater_ = std::make_unique<Updater>(Updater::Options{
        .source = *feed_,
        .timers = *shell_,
        .currentVersion = SAKUYA_VERSION,
        .settingsFile = joinPath(dataDir_, "desktop.json"),
        .log = [this](const std::string& line) { log_.line(line); },
        // So the new version starts from a quiet, saved state.
        .beforeInstall =
            [this](std::function<void(const std::string&)> done) {
              std::thread([this, done, url = url_] {
                std::string error;
                try {
                  backUp(url);
                } catch (const std::exception& err) {
                  error = err.what();
                }
                shell_->post([this, done, error] {
                  stopServer();
                  done(error);
                });
              }).detach();
            },
        .onChange =
            [this](const Json& state) {
              refreshMenu();
              shell_->runInPage("window.__sakuyaDesktop?.changed(" + dump(state) + ")");
            },
        .afterFailedInstall =
            [this] {
              stopping_ = false;
              url_.clear();
              startServer();
            },
    });
    updater_->start();
  }

  // --- What the page asks for ---

  static Json frame(WindowState state) {
    return {{"maximized", state.maximized}, {"fullscreen", state.fullscreen}, {"resizeTop", PAGE_COVERS_TOP_EDGE}};
  }

  Json pageMenu() const {
    Json out = Json::array();
    for (const auto& item : menu_)
      if (!item.trayOnly) out.push_back({{"label", item.label}, {"enabled", item.enabled}, {"checked", item.checked ? Json(*item.checked) : Json()}});
    return out;
  }

  void onPageMessage(const std::string& text) {
    const Json message = Json::parse(text, nullptr, false);
    if (!message.is_object() || !message.contains("id") || !message["id"].is_number_integer()) return;
    const std::string call = message.value("call", "");
    Json reply;
    if (call == "frame") reply = frame(shell_->windowState());
    else if (call == "minimize") shell_->minimize();
    else if (call == "maximize") shell_->toggleMaximize();
    else if (call == "close") shell_->hide();
    else if (call == "drag") shell_->drag();
    else if (call == "resizeTop") shell_->resizeTop();
    else if (call == "menu") reply = pageMenu();
    else if (call == "choose") {
      for (const auto& item : menu_)
        if (item.click && item.enabled && message["value"] == item.label) shell_->post(item.click);
    } else if (updater_) {
      if (call == "state") reply = updater_->state();
      else if (call == "check") updater_->check(true);
      else if (call == "install") updater_->install();
      else if (call == "auto") updater_->setAutoUpdate(message.value("value", false));
      else if (call == "dismiss") updater_->dismissUpdated();
    }
    shell_->runInPage("window.__sakuyaDesktop?.reply(" + dump(message["id"]) + "," + dump(reply) + ")");
  }

  std::string dataDir_;
  Log log_;
  std::string logFile_;
  std::string token_ = toHex(randomBytes(32));
  std::unique_ptr<Shell> shell_;
  std::shared_ptr<Child> server_;
  std::unique_ptr<ReleaseFeed> feed_;
  std::unique_ptr<Updater> updater_;
  std::string url_;
  std::vector<MenuItem> menu_;
  Start start_;
  bool quitting_ = false, stopping_ = false;
};

}  // namespace

int main(int argc, char** argv) {
  Start start = Start::Window;
  for (int i = 1; i < argc; i++) {
    const std::string_view arg = argv[i];
    if (arg == "--browser") start = Start::Browser;
    if (arg == "--server" || arg == "--hidden") start = Start::Hidden;
  }
  // The Electron versions start the new AppImage like this as they quit, only to put it in place.
  if (getEnv("APPIMAGE_EXIT_AFTER_INSTALL") == "true") return 0;
#ifndef _WIN32
  std::signal(SIGPIPE, SIG_IGN);
  static sigset_t signals;
  sigemptyset(&signals);
  for (const int signal : {SIGINT, SIGTERM, SIGHUP}) sigaddset(&signals, signal);
  pthread_sigmask(SIG_BLOCK, &signals, nullptr);
#endif
  // The install folder is read-only (an AppImage mount) or replaced on update, so config and data live in
  // ~/.sakuya, the folder the server prefers anyway when it exists.
  const std::string dataDir = joinPath(homeDir(), ".sakuya");
  makeDirs(dataDir);
  if (!claimInstance(dataDir, getEnv("APPIMAGE_SILENT_INSTALL") == "true" ? 15'000 : 0, start == Start::Browser)) return 0;
  static Desktop desktop(dataDir, start);
#ifndef _WIN32
  std::thread([] {
    int signal = 0;
    sigwait(&signals, &signal);
    desktop.stop();
  }).detach();
#endif
  desktop.run();
  // Not a return: that takes apart what other threads still use.
  std::fflush(nullptr);
  std::_Exit(0);
}
