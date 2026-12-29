#include "core/events.hpp"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>

#include "core/lock.hpp"

namespace sakuya {
namespace {

using Clock = std::chrono::steady_clock;
struct Timer {
  Clock::time_point due;
  i64 every = 0;
  std::function<void()> fn;
};
struct Timers {
  std::mutex mutex;
  std::condition_variable changed;
  std::map<TimerId, Timer> all;
  std::set<std::pair<Clock::time_point, TimerId>> order;
  TimerId last = 0;

  void loop() {
    std::unique_lock guard(mutex);
    for (;;) {
      if (order.empty()) {
        changed.wait(guard);
        continue;
      }
      const auto [due, id] = *order.begin();
      if (Clock::now() < due) {
        changed.wait_until(guard, due);
        continue;
      }
      guard.unlock();
      {
        Locked lock;
        // Looked up only now: whoever held the lock may have cleared it.
        std::function<void()> fn;
        guard.lock();
        if (auto it = all.find(id); it != all.end()) {
          fn = it->second.fn;
          order.erase({due, id});
          if (it->second.every) {
            it->second.due = Clock::now() + std::chrono::milliseconds(it->second.every);
            order.insert({it->second.due, id});
          } else {
            all.erase(it);
          }
        }
        guard.unlock();
        try {
          if (fn) fn();
        } catch (const std::exception& err) {
          logError(std::string("timer: ") + err.what());
        }
      }
      guard.lock();
    }
  }

  TimerId add(i64 delay, i64 every, std::function<void()> fn) {
    std::lock_guard guard(mutex);
    if (!last) std::thread([this] { loop(); }).detach();
    const TimerId id = ++last;
    const auto due = Clock::now() + std::chrono::milliseconds(delay);
    all[id] = {due, every, std::move(fn)};
    order.insert({due, id});
    changed.notify_one();
    return id;
  }
};

Timers& timers() {
  static Timers& t = *new Timers;
  return t;
}

}  // namespace

TimerId setTimer(i64 delayMs, std::function<void()> fn) { return timers().add(delayMs, 0, std::move(fn)); }
TimerId setRepeating(i64 everyMs, std::function<void()> fn) { return timers().add(everyMs, everyMs, std::move(fn)); }
void clearTimer(TimerId id) {
  auto& t = timers();
  std::lock_guard guard(t.mutex);
  if (auto it = t.all.find(id); it != t.all.end()) {
    t.order.erase({it->second.due, id});
    t.all.erase(it);
  }
}

}  // namespace sakuya
