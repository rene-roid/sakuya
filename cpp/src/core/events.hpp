#pragma once
#include <functional>
#include <map>

#include "core/util.hpp"

namespace sakuya {

/** Listeners for one kind of event. Used with the app lock held. */
template <class... Args>
class Events {
 public:
  using Listener = std::function<void(const Args&...)>;

  int on(Listener fn) {
    listeners_[++last_] = std::move(fn);
    return last_;
  }
  void off(int id) { listeners_.erase(id); }
  bool empty() const { return listeners_.empty(); }
  void emit(const Args&... args) {
    const auto now = listeners_;  // a listener may remove itself
    for (const auto& [id, fn] : now) fn(args...);
  }

 private:
  std::map<int, Listener> listeners_;
  int last_ = 0;
};

using TimerId = std::uint64_t;
/**
 * setTimeout / setInterval. `fn` runs on the timer thread with the app lock held, so it has to be quick;
 * start a `background` for anything slow.
 */
TimerId setTimer(i64 delayMs, std::function<void()> fn);
TimerId setRepeating(i64 everyMs, std::function<void()> fn);
/** Once this returns, `fn` will not start any more. Fine for an id that already ran, or 0. */
void clearTimer(TimerId id);

}  // namespace sakuya
