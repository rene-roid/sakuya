#include "headless.hpp"

namespace sakuya::desktop {

void HeadlessShell::run() {
  std::unique_lock lock(mutex_);
  while (!done_) {
    if (tasks_.empty()) {
      cv_.wait(lock);
      continue;
    }
    const auto first = tasks_.begin();
    if (const i64 left = first->first - nowMs(); left > 0) {
      cv_.wait_for(lock, std::chrono::milliseconds(left));
      continue;
    }
    const auto fn = std::move(first->second.fn);
    tasks_.erase(first);
    lock.unlock();
    fn();
    lock.lock();
  }
}

void HeadlessShell::quit() {
  std::lock_guard lock(mutex_);
  done_ = true;
  cv_.notify_all();
}

int HeadlessShell::after(i64 ms, std::function<void()> fn) {
  std::lock_guard lock(mutex_);
  tasks_.emplace(nowMs() + ms, Task{++lastId_, std::move(fn)});
  cv_.notify_all();
  return lastId_;
}

void HeadlessShell::post(std::function<void()> fn) { after(0, std::move(fn)); }

void HeadlessShell::cancel(int id) {
  std::lock_guard lock(mutex_);
  std::erase_if(tasks_, [id](const auto& task) { return task.second.id == id; });
}

}  // namespace sakuya::desktop
