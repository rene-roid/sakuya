#include "core/lock.hpp"

#include <chrono>
#include <exception>

#include "core/util.hpp"

namespace sakuya {

AppLock& appLock() {
  // Never destroyed: detached threads may still be waiting on it while the process exits.
  static AppLock& lock = *new AppLock;
  return lock;
}

void AppLock::acquire(int depth) {
  std::unique_lock guard(mutex_);
  if (depth_ == 0 && waiting_.empty()) {
    owner_ = std::this_thread::get_id();
    depth_ = depth;
    return;
  }
  Waiter me;
  waiting_.push_back(&me);
  me.cv.wait(guard, [&] { return me.turn; });
  // releaseAll() already took this waiter off the queue and left depth_ at -1, so nobody slipped in.
  owner_ = std::this_thread::get_id();
  depth_ = depth;
}

int AppLock::releaseAll() {
  std::lock_guard guard(mutex_);
  const int depth = depth_;
  owner_ = std::thread::id{};
  if (waiting_.empty()) {
    depth_ = 0;
  } else {
    depth_ = -1;
    Waiter* next = waiting_.front();
    waiting_.pop_front();
    next->turn = true;
    next->cv.notify_one();
  }
  return depth;
}

void AppLock::lock() {
  if (heldByMe()) {
    depth_++;
    return;
  }
  acquire(1);
}

void AppLock::unlock() {
  if (depth_ > 1) {
    depth_--;
    return;
  }
  releaseAll();
}

Unlocked::Unlocked() : depth_(appLock().heldByMe() ? appLock().releaseAll() : 0) {}
Unlocked::~Unlocked() {
  if (depth_) appLock().acquire(depth_);
}

void yieldLock() { Unlocked others; }

void background(const char* what, std::function<void()> fn) {
  std::thread([what, fn = std::move(fn)] {
    Locked lock;
    try {
      fn();
    } catch (const std::exception& err) {
      logError(std::string(what) + ": " + err.what());
    }
  }).detach();
}

void inParallel(const std::vector<std::function<void()>>& tasks) {
  std::exception_ptr first;
  std::mutex mutex;
  auto guarded = [&](const std::function<void()>& task) {
    Locked lock;
    try {
      task();
    } catch (...) {
      std::lock_guard guard(mutex);
      if (!first) first = std::current_exception();
    }
  };
  if (tasks.size() == 1) {
    guarded(tasks[0]);
  } else {
    std::vector<std::thread> threads;
    for (auto& task : tasks) threads.emplace_back([&guarded, &task] { guarded(task); });
    Unlocked wait;
    for (auto& t : threads) t.join();
  }
  if (first) std::rethrow_exception(first);
}

bool Signal::waitOnce(long ms) {
  std::unique_lock guard(mutex_);
  const auto seen = version_;
  bool notified = true;
  {
    // The version is read before the lock goes, so a notify in between is not missed.
    guard.unlock();
    Unlocked others;
    guard.lock();
    auto changed = [&] { return version_ != seen; };
    if (ms < 0) cv_.wait(guard, changed);
    else notified = cv_.wait_for(guard, std::chrono::milliseconds(ms), changed);
    guard.unlock();
  }
  return notified;
}

void Signal::notifyAll() {
  std::lock_guard guard(mutex_);
  version_++;
  cv_.notify_all();
}

}  // namespace sakuya
