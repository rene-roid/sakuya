#pragma once
// What differs per operating system: the window, the tray, and how an app starts at login, replaces itself
// and notices it is already running. linux.cpp and windows.cpp each implement all of it.
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "updates.hpp"

namespace sakuya::desktop {

struct MenuItem {
  std::string label;
  std::function<void()> click;
  bool enabled = true;
  /** Set for one with a check mark. */
  std::optional<bool> checked;
  /** Of no use inside the window. */
  bool trayOnly = false;
  static MenuItem separator() { return {}; }
};

struct WindowState {
  bool maximized = false, fullscreen = false;
};

/**
 * The window, the tray icon and the main loop. Every callback comes on the thread that calls `run`.
 * The window has no title bar: the page draws one, and calls `minimize` and the ones after it.
 */
class Shell : public Timers {
 public:
  struct Options {
    std::string title;
    /** The icon as a PNG file. */
    std::string icon;
    /** Cookies and what the page stores. */
    std::string storageDir;
    /** Runs in our own pages before their scripts. */
    std::string pageScript;
    std::function<void(const std::string& line)> log;
    std::function<void(const std::string& message)> onPageMessage;
    std::function<void(WindowState)> onWindowState;
    /** The tray icon was clicked, or Sakuya was started again, with `--browser` or without. */
    std::function<void(bool browser)> onOpen;
    /** The system is ending the session, or asked us to stop. */
    std::function<void()> onStop;
  };
  /** Without a display or a web view it still works: `show` then opens the browser. */
  static std::unique_ptr<Shell> create(Options options);

  virtual void run() = 0;
  virtual void quit() = 0;
  /** From any thread: run `fn` on the main one. */
  virtual void post(std::function<void()> fn) = 0;
  /** In the tray. */
  virtual void setMenu(const std::vector<MenuItem>& items) = 0;
  /** Raise the window, opened at `url` the first time. Closing it only hides it. */
  virtual void show(const std::string& url) = 0;
  /** The server is at a new address: load that, if there is a window. */
  virtual void reload(const std::string& url) = 0;
  virtual void runInPage(const std::string& script) = 0;
  virtual WindowState windowState() = 0;
  virtual void minimize() = 0;
  virtual void toggleMaximize() = 0;
  /** As its close button does. */
  virtual void hide() = 0;
  /** Move the window with the pointer until its button is let go. */
  virtual void drag() = 0;
  /** The same for its top edge, on a system where the page covers that. */
  virtual void resizeTop() = 0;
  /** Waits until the user has closed it. */
  virtual void showError(const std::string& title, const std::string& message) = 0;
};

/** Whether the page has to offer the top edge for resizing. */
extern const bool PAGE_COVERS_TOP_EDGE;

void openInBrowser(const std::string& url);

/** "http://localhost:3000" of any address there. */
std::string originOf(const std::string& url);

/**
 * True when no other copy of the app runs for this user. If one does, it is asked to show its window or
 * open the browser, unless it
 * ends within `waitMs`: the copy an update starts can be up before the old one is gone.
 */
bool claimInstance(const std::string& dataDir, i64 waitMs, bool browser);

bool startsAtLogin();
void setStartAtLogin(bool on);

/** Only an AppImage and what the Windows installer put there can replace themselves; a package manager's copy is its own. */
bool canUpdate();
/** The name of the feed's file for this system. */
std::string feedFile();
/**
 * Replace the app with the downloaded `file`, and start that with `restart`. The app has to quit right after.
 * Throws when it can't, with nothing changed.
 */
void installUpdate(const std::string& file, bool restart);

}  // namespace sakuya::desktop
