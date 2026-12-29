#pragma once
#include <exception>
#include <functional>
#include <map>
#include <memory>

#include "core/lock.hpp"
#include "core/util.hpp"

namespace sakuya {

/**
 * Work on one item that several may ask for at once: whoever comes second waits for the first and gets the
 * same answer, or the same exception. Used with the app lock held; `work` lets go of it while it is slow.
 */
template <class T>
class SharedRuns {
 public:
  T run(i64 key, const std::function<T()>& work) {
    if (const auto it = running_.find(key); it != running_.end()) {
      const auto other = it->second;
      changed_.wait([&] { return other->done; });
      if (other->error) std::rethrow_exception(other->error);
      return other->result;
    }
    const auto mine = running_[key] = std::make_shared<Run>();
    try {
      mine->result = work();
    } catch (...) {
      mine->error = std::current_exception();
    }
    mine->done = true;
    running_.erase(key);
    changed_.notifyAll();
    if (mine->error) std::rethrow_exception(mine->error);
    return mine->result;
  }

 private:
  struct Run {
    bool done = false;
    T result{};
    std::exception_ptr error;
  };
  std::map<i64, std::shared_ptr<Run>> running_;
  Signal changed_;
};

}  // namespace sakuya
