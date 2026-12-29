#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace sakuya {

/**
 * One lock for the application's state: the database connection, the caches, the queues.
 *
 * A request handler or job step holds it from start to finish, so nothing it reads can change halfway
 * and no function needs a lock of its own. Slow work that touches none of that state (reading and
 * decoding files, ffmpeg, a model) lets go of it with `Unlocked`, and everything else gets its turn.
 * Anything read before an `Unlocked` may be out of date after it.
 *
 * First come, first served: with an ordinary mutex, a job that lets go and takes it again a moment later
 * nearly always wins, and requests wait until the whole job is over.
 */
class AppLock {
 public:
  void lock();
  void unlock();
  bool heldByMe() const { return owner_ == std::this_thread::get_id(); }

 private:
  friend class Unlocked;
  struct Waiter {
    std::condition_variable cv;
    bool turn = false;
  };
  int releaseAll();
  void acquire(int depth);

  std::mutex mutex_;
  std::deque<Waiter*> waiting_;
  std::atomic<std::thread::id> owner_{};
  int depth_ = 0;
};

AppLock& appLock();

/** Holds the lock for a scope. Fine to nest. */
class Locked {
 public:
  Locked() { appLock().lock(); }
  ~Locked() { appLock().unlock(); }
  Locked(const Locked&) = delete;
};

/** Lets go of the lock for a scope, however deeply it is held, and takes it back after. Does nothing if it isn't held. */
class Unlocked {
 public:
  Unlocked();
  ~Unlocked();
  Unlocked(const Unlocked&) = delete;

 private:
  int depth_;
};

/** Let everyone else who is waiting go first. For loops that write a lot. */
void yieldLock();

/** Run `fn` on a thread of its own, holding the lock. An exception is logged as `what`. */
void background(const char* what, std::function<void()> fn);

/** Run every task on its own thread, each holding the lock, and wait for all. Rethrows the first exception. */
void inParallel(const std::vector<std::function<void()>>& tasks);

/** A condition to wait for while the lock is held; waiting lets go of it. Notify with the lock held. */
class Signal {
 public:
  template <class Pred>
  void wait(Pred ready) {
    while (!ready()) waitOnce(-1);
  }
  /** False when `ms` passed without a notify. */
  bool waitOnce(long ms);
  void notifyAll();

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  unsigned long version_ = 0;
};

}  // namespace sakuya
