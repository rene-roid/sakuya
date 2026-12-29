#include "app/jobs.hpp"

#include <algorithm>
#include <deque>
#include <set>
#include <thread>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"

namespace sakuya {
namespace {

struct Queued {
  i64 id;
  JobFn fn;
  std::string key;
};
struct Queue {
  std::deque<Queued> waiting;
  std::set<std::string> runningKeys;
  int running = 0;
};
Queue& queue() {
  static Queue& q = *new Queue;
  return q;
}

/** Each progress update is a database write plus a message to every open tab. */
constexpr i64 PROGRESS_EVERY_MS = 250;

#define JOB_COLUMNS \
  "id, type, library_id AS libraryId, label, status, progress, total, log, created_at AS createdAt, updated_at AS updatedAt"

Json jobRow(i64 id) { return db().rowOrNull("SELECT " JOB_COLUMNS " FROM jobs WHERE id = ?", id); }

void broadcast(i64 id) {
  if (jobEvents().empty()) return;
  if (const Json row = jobRow(id); !row.is_null()) jobEvents().emit(row);
}

void patchJob(i64 id, const char* status, const JobPatch& patch) {
  try {
    db().run(
        "UPDATE jobs SET status = COALESCE(?, status), progress = COALESCE(?, progress), total = COALESCE(?, total),"
        " log = COALESCE(?, log), updated_at = ? WHERE id = ?",
        status ? std::optional<std::string>(status) : std::nullopt, patch.progress, patch.total, patch.log, nowMs(), id);
    broadcast(id);
  } catch (const std::exception& err) {
    logError("[job " + std::to_string(id) + "] could not record its state: " + err.what());
  }
}

void pump();

void runJob(const Queued& job) {
  patchJob(job.id, "running", {});
  JobHandle handle(job.id);
  try {
    const std::string closing = job.fn(handle);
    const Json row = jobRow(job.id);
    JobPatch last;
    const i64 total = row.is_null() ? 0 : row["total"].get<i64>(), progress = row.is_null() ? 0 : row["progress"].get<i64>();
    last.progress = total ? total : progress ? progress : 100;
    if (!closing.empty()) last.log = closing;
    else if (row.is_null()) last.log = "Completed.";
    patchJob(job.id, "done", last);
  } catch (const std::exception& err) {
    logError("[job " + std::to_string(job.id) + "] failed: " + err.what());
    patchJob(job.id, "error", {.log = "Error: " + std::string(err.what())});
  }
}

void pump() {
  Queue& q = queue();
  while (q.running < app().limits.jobConcurrency) {
    const auto next = std::find_if(q.waiting.begin(), q.waiting.end(),
                                   [&](const Queued& job) { return job.key.empty() || !q.runningKeys.contains(job.key); });
    if (next == q.waiting.end()) return;
    Queued job = std::move(*next);
    q.waiting.erase(next);
    q.running++;
    if (!job.key.empty()) q.runningKeys.insert(job.key);
    background("job", [job = std::move(job)] {
      runJob(job);
      Queue& all = queue();
      all.running--;
      if (!job.key.empty()) all.runningKeys.erase(job.key);
      pump();
      // Decoding pictures leaves tens of MB in the heap that nothing uses again until the next job.
      if (!all.running) {
        Unlocked others;
        trimHeap();
      }
    });
  }
}

}  // namespace

Events<Json>& jobEvents() {
  static Events<Json>& events = *new Events<Json>;
  return events;
}

void JobHandle::update(const JobPatch& patch) { patchJob(id, nullptr, patch); }

Json enqueueJob(const std::string& type, const std::string& label, JobFn fn, std::optional<i64> libraryId, const std::string& key) {
  Queue& q = queue();
  if (!key.empty())
    for (const auto& job : q.waiting)
      if (job.key == key) return jobRow(job.id);
  const i64 now = nowMs();
  db().run("INSERT INTO jobs (type, label, library_id, status, log, created_at, updated_at) VALUES (?, ?, ?, 'queued', 'Queued…', ?, ?)",
           type, label, libraryId, now, now);
  const i64 id = db().lastId();
  const Json row = jobRow(id);
  q.waiting.push_back({id, std::move(fn), key});
  broadcast(id);
  // Not here: the caller may ask for the same job twice, and the second must find the first still waiting.
  setTimer(0, pump);
  return row;
}

Json listJobs(int limit) { return db().rows("SELECT " JOB_COLUMNS " FROM jobs ORDER BY id DESC LIMIT ?", limit); }

int fileWorkers() {
  static const int workers = std::clamp(int((app().limits.maxCpus ? *app().limits.maxCpus : availableCpus()) / 2), 1, 4);
  return workers;
}

int eachWithProgress(JobHandle& job, std::size_t count, const std::function<std::string(std::size_t, std::size_t)>& progressLog,
                     const std::function<std::string(std::size_t)>& failMessage, const std::function<void(std::size_t)>& fn, int workers) {
  // Everything here is guarded by the app lock.
  std::size_t next = 0, done = 0;
  int errors = 0;
  i64 reportedAt = 0;
  TimerId timer = 0;
  auto report = [&] {
    timer = 0;
    reportedAt = nowMs();
    job.update({.progress = i64(done), .log = progressLog(done, count)});
  };
  auto work = [&] {
    while (next < count) {
      const std::size_t i = next++;
      try {
        fn(i);
      } catch (const std::exception& err) {
        errors++;
        logError(failMessage(i) + " " + err.what());
      }
      done++;
      // Held back rather than dropped, so the count is right while a long item runs.
      if (!timer) timer = setTimer(std::max<i64>(0, reportedAt + PROGRESS_EVERY_MS - nowMs()), report);
      yieldLock();
    }
  };
  inParallel(std::vector<std::function<void()>>(std::size_t(std::clamp<i64>(workers, 1, std::max<i64>(1, i64(count)))), work));
  clearTimer(timer);
  if (count) report();
  return errors;
}

}  // namespace sakuya
