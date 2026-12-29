#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/events.hpp"
#include "core/json.hpp"

namespace sakuya {

/** Every change to a job, as the API shows it. */
Events<Json>& jobEvents();

struct JobPatch {
  std::optional<i64> progress = {};
  std::optional<i64> total = {};
  std::optional<std::string> log = {};
};

/** A running job. */
class JobHandle {
 public:
  explicit JobHandle(i64 id) : id(id) {}
  const i64 id;
  /** Never throws: a full disk while noting progress must not end the work. */
  void update(const JobPatch& patch);
};

/** Runs on a thread of its own, holding the app lock. Gives the closing log line, or "" to keep the last one. */
using JobFn = std::function<std::string(JobHandle&)>;

/**
 * Queue a job; the row as the API shows it. Jobs that share a `key` never run at the same time. Asking
 * for a key that is still waiting returns that job, since it has not started and will see the same state.
 */
Json enqueueJob(const std::string& type, const std::string& label, JobFn fn, std::optional<i64> libraryId = {}, const std::string& key = "");

/** Newest first. */
Json listJobs(int limit = 50);

/** How many files a job may decode at once: half the cores, so browsing stays quick, and at most four. */
int fileWorkers();

/**
 * Run `fn(i)` for every index below `count`, `workers` at a time, logging and counting failures rather than
 * stopping at the first. In order of starting. `fn` runs with the app lock held. Returns the failures.
 */
int eachWithProgress(JobHandle& job, std::size_t count, const std::function<std::string(std::size_t done, std::size_t total)>& progressLog,
                     const std::function<std::string(std::size_t index)>& failMessage, const std::function<void(std::size_t index)>& fn,
                     int workers = 1);


}  // namespace sakuya
