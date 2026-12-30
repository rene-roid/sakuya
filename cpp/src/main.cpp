#include <atomic>
#include <csignal>
#include <cstdlib>
#include <thread>

#include "app/auth.hpp"
#include "app/config.hpp"
#include "app/database.hpp"
#include "app/launcher.hpp"
#include "app/server.hpp"
#include "app/storage.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "routes/routes.hpp"
#include "services/downloads.hpp"
#include "services/media_files.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

using namespace sakuya;

namespace {

/** ffmpeg and gallery-dl would otherwise outlive the server, and the next start runs a second copy of each. */
[[noreturn]] void quit() {
  killChildren();
  // Not exit(): that takes apart what other threads still use. The database is safe to leave at any point.
  std::_Exit(0);
}

#ifdef _WIN32
BOOL WINAPI onConsoleEvent(DWORD) { quit(); }
void stopOnSignal() { SetConsoleCtrlHandler(onConsoleEvent, TRUE); }

std::vector<std::string> arguments(int, char**) {
  int count = 0;
  wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count);
  std::vector<std::string> out;
  for (int i = 0; i < count; i++) {
    std::string text(WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text.data(), int(text.size()), nullptr, nullptr);
    text.pop_back();  // the closing zero
    out.push_back(std::move(text));
  }
  LocalFree(wide);
  return out;
}
#else
/** One thread waits for them: a signal handler may do next to nothing. Before any other thread starts. */
void stopOnSignal() {
  std::signal(SIGPIPE, SIG_IGN);
  static sigset_t signals;
  sigemptyset(&signals);
  sigaddset(&signals, SIGINT);
  sigaddset(&signals, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &signals, nullptr);
  std::thread([] {
    int signal = 0;
    sigwait(&signals, &signal);
    quit();
  }).detach();
}

std::vector<std::string> arguments(int argc, char** argv) { return {argv, argv + argc}; }
#endif

void registerRoutes(Router& router) {
  setUpRouter(router);
  registerUploadRoutes(router);
  registerLibraryRoutes(router);
  registerMediaRoutes(router);
  registerDiscoverRoutes(router);
  registerTagRoutes(router);
  registerSystemRoutes(router);
  registerTaggerRoutes(router);
  registerCharacterRoutes(router);
  registerSemanticRoutes(router);
  registerDownloaderRoutes(router);
  registerBoardRoutes(router);
  registerBackupRoutes(router);
  registerTrashRoutes(router);
}

/** Once the port is ours: this touches what belongs to a running server, and a second copy never gets here. */
void onListening() {
  const App& a = app();
  resetInterrupted();
  clearStaleFrames();
  clearStaleTranscodes();
  if (a.dataDirPinned.empty()) clearMoveLeftovers({a.homeDataDir, a.localDataDir});
  // The desktop app opens the address it reads here.
  logInfo("Sakuya server listening on " + localUrl(a.config.host, a.config.port));
  if (a.config.host == "127.0.0.1") logInfo("Bound to loopback only. Set server.host to 0.0.0.0 to serve other machines.");
  logInfo("Config: " + a.configFile);
  logInfo("Data dir: " + a.dataDir);
  if (const auto limits = describeLimits(a.limitsReport); !limits.empty()) logInfo(limits);
  finishInterrupted();
  startScheduler();
  resumeDownloads();
  startTrashPurge();
  watchConfigFile();
}

}  // namespace

int main(int argc, char** argv) {
  const auto args = arguments(argc, argv);
  if (args.size() > 1 && (args[1] == "--version" || args[1] == "-v")) {
    logInfo(SAKUYA_VERSION);
    return 0;
  }
  try {
    if (const auto code = applyHardLimits(args)) return *code;
    stopOnSignal();
#ifdef __linux__
    // The static ffmpeg looks for the system's character set modules, and crashes on ones built for
    // another glibc. It has the ones it needs.
    setEnv("GCONV_PATH", "/nonexistent");
#endif
    openApp(args[0].c_str());
    Server server;
    registerRoutes(server.router);
    server.bind(app().config.host, app().config.port);
    background("start", onListening);
    server.run();
  } catch (const std::exception& err) {
    logError(std::string("[sakuya] ") + err.what());
    return 1;
  }
  return 0;
}
