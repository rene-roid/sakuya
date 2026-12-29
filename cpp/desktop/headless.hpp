#pragma once
#include <condition_variable>
#include <map>
#include <mutex>

#include "platform.hpp"

namespace sakuya::desktop {

/** No window and no tray: the page opens in the browser. For a system without the libraries, or without a display. */
class HeadlessShell : public Shell {
 public:
  explicit HeadlessShell(Options options) : o_(std::move(options)) {}
  void run() override;
  void quit() override;
  void post(std::function<void()> fn) override;
  int after(i64 ms, std::function<void()> fn) override;
  void cancel(int id) override;
  void setMenu(const std::vector<MenuItem>&) override {}
  void show(const std::string& url) override { openInBrowser(url); }
  void reload(const std::string&) override {}
  void runInPage(const std::string&) override {}
  WindowState windowState() override { return {}; }
  void minimize() override {}
  void toggleMaximize() override {}
  void hide() override {}
  void drag() override {}
  void resizeTop() override {}
  void showError(const std::string& title, const std::string& message) override { logError(title + ": " + message); }

 private:
  struct Task {
    int id;
    std::function<void()> fn;
  };
  Options o_;
  std::mutex mutex_;
  std::condition_variable cv_;
  /** By the time to run at. */
  std::multimap<i64, Task> tasks_;
  int lastId_ = 0;
  bool done_ = false;
};

}  // namespace sakuya::desktop
