#include <map>

#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/events.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

/** How often schedules are checked. The shortest interval the settings page offers is 15 minutes. */
constexpr i64 CHECK_MS = 60'000;

bool activeJobFor(std::optional<i64> libraryId, const std::string& jobType) {
  return db().getInt("SELECT 1 FROM jobs WHERE library_id IS ? AND type = ? AND status IN ('queued', 'running') LIMIT 1", libraryId, jobType).has_value();
}

std::vector<i64> untranscodedIds(std::optional<i64> libraryId) { return mediaIdsWhere("type = 'video' AND transcoded_at IS NULL", libraryId); }

struct CatchUp {
  const char* label;
  std::vector<i64> (*pending)(std::optional<i64> libraryId);
  std::string (*run)(JobHandle& job, const std::vector<i64>& mediaIds);
};

const CatchUp& catchUpOf(const std::string& jobType) {
  static const std::map<std::string, CatchUp> all = {
      {"tag", {"AI tag", untaggedMediaIds, runTagJob}},
      {"hash", {"Compute image hashes", unhashedImageIds, runHashJob}},
      {"transcode", {"Transcode", untranscodedIds, runTranscodeJob}},
      {"characters", {"Find characters", unscannedMediaIds, runCharacterJob}},
      {"embeddings", {"Index for search", unembeddedMediaIds, runEmbeddingJob}},
  };
  return all.at(jobType);
}

/**
 * Queue a job that brings one library up to date, or return null when nothing is pending. It reads the pending
 * ids when it starts, not when it is queued, so one still waiting covers what later scans index. One per
 * library and type runs at a time, so the next one starts after the current one has marked its ids done.
 */
Json enqueueCatchUp(const std::string& jobType, i64 libraryId) {
  const CatchUp& what = catchUpOf(jobType);
  if (what.pending(libraryId).empty()) return nullptr;
  const std::string library = db().getText("SELECT name FROM libraries WHERE id = ?", libraryId).value_or("Library");
  return enqueueJob(jobType, std::string(what.label) + ": " + library,
                    [&what, libraryId](JobHandle& job) { return what.run(job, what.pending(libraryId)); }, libraryId,
                    jobType + ":" + std::to_string(libraryId));
}

Json dispatchTag(i64 libraryId) { return aiTaggingEnabled() && modelReady() ? enqueueCatchUp("tag", libraryId) : Json(); }

/** Queue one scheduled job for a library (none for the global types). Null when there was nothing to start. */
Json dispatch(const std::string& jobType, std::optional<i64> libraryId) {
  if (activeJobFor(libraryId, jobType)) return nullptr;
  try {
    if (jobType == "cleanup") return enqueueCleanupJob();
    if (jobType == "backup") return enqueueBackupJob();
    if (!libraryId) return nullptr;
    if (jobType == "scan") return enqueueScanJob(*libraryId);
    return jobType == "tag" ? dispatchTag(*libraryId) : enqueueCatchUp("hash", *libraryId);
  } catch (const std::exception& err) {
    logError("[job-scheduler] failed to dispatch " + jobType + " for library " + (libraryId ? std::to_string(*libraryId) : "null") + ": " + err.what());
    return nullptr;
  }
}

i64 lastRun(const std::string& jobType, std::optional<i64> libraryId) {
  // By the files, not the job history: a restored or hand-copied backup counts too.
  if (jobType == "backup") {
    const Json backups = listBackups();
    return backups.empty() ? 0 : backups[0]["createdAt"].get<i64>();
  }
  return db().count("SELECT created_at FROM jobs WHERE type = ? AND library_id IS ? ORDER BY id DESC LIMIT 1", jobType, libraryId);
}

std::vector<i64> libraryIds() { return db().ids("SELECT id FROM libraries"); }

}  // namespace

Json resolveSchedule(const std::string& jobType, std::optional<i64> libraryId) {
  // An older database can hold a 0 for "all libraries".
  if (libraryId == 0) libraryId.reset();
  {
    auto c = db().query("SELECT mode, interval_minutes, use_global FROM job_schedules WHERE job_type = ? AND library_id IS ?", jobType, libraryId);
    if (c.next() && !(libraryId && c.i(2))) return {{"mode", c.s(0)}, {"intervalMinutes", c.i(1)}};
  }
  if (libraryId) return resolveSchedule(jobType, std::nullopt);
  // Before anyone has saved one.
  if (jobType == "backup") return {{"mode", "interval"}, {"intervalMinutes", 1440}};
  return {{"mode", "off"}, {"intervalMinutes", 0}};
}

/** "Run now" from the settings page: the same per-library jobs a scan queues, so running both does each file once. */
Json catchUpEveryLibrary(const std::string& jobType) {
  Json first;
  for (const i64 id : libraryIds())
    if (Json job = enqueueCatchUp(jobType, id); first.is_null()) first = std::move(job);
  return first;
}

void dispatchAfterScan(i64 libraryId) {
  if (resolveSchedule("tag", libraryId)["mode"] == "after-scan") dispatchTag(libraryId);
  if (resolveSchedule("hash", libraryId)["mode"] == "after-scan") enqueueCatchUp("hash", libraryId);
  if (videoTranscodeEnabled()) enqueueCatchUp("transcode", libraryId);
  if (characterDetectionEnabled() && characterModelsReady()) enqueueCatchUp("characters", libraryId);
  enqueueSpriteCatchUp(libraryId);
  if (semanticSearchEnabled() && clipModelsReady()) enqueueCatchUp("embeddings", libraryId);
}

/**
 * With a `jobType`: that one, now, for every library in scope. Without: every job that is set to run. A scan
 * then runs unless it is off, tag and hash only when they have an interval of their own, since "after scan"
 * lets them ride along with the scan.
 */
int runAllNow(std::optional<i64> libraryId, const std::optional<std::string>& jobType) {
  int started = 0;
  const auto start = [&](const std::string& type, std::optional<i64> library) {
    if (!dispatch(type, library).is_null()) started++;
  };
  for (const i64 id : libraryId ? std::vector<i64>{*libraryId} : libraryIds()) {
    for (const std::string type : {"scan", "tag", "hash"}) {
      if (jobType && *jobType != type) continue;
      const std::string mode = resolveSchedule(type, id)["mode"];
      if (jobType || (type == "scan" ? mode != "off" : mode == "interval")) start(type, id);
    }
  }
  if (libraryId) return started;
  if (jobType ? *jobType == "cleanup" : resolveSchedule("cleanup", {})["mode"] == "interval") start("cleanup", {});
  // A backup only runs when asked for by name: "run everything" is about the libraries.
  if (jobType == "backup") start("backup", {});
  return started;
}

/**
 * The last attempt counts too, so a failing job is not retried every check, nor one that finds nothing to do.
 * Keyed to what already ran rather than to a timer started at boot: "every 24 hours" never came round on a
 * computer switched off each night.
 */
bool checkSchedule(const std::string& jobType, std::optional<i64> libraryId, i64 now) {
  static std::map<std::pair<std::string, std::optional<i64>>, i64> attempts;
  const Json schedule = resolveSchedule(jobType, libraryId);
  const i64 minutes = schedule["intervalMinutes"].get<i64>();
  if (schedule["mode"] != "interval" || minutes <= 0) return false;
  i64& attempt = attempts[{jobType, libraryId}];
  if (now - std::max(lastRun(jobType, libraryId), attempt) < minutes * 60'000) return false;
  attempt = now;
  dispatch(jobType, libraryId);
  return true;
}

/** Schedules and libraries are read at each check, so a change to either needs nothing re-armed. */
void startScheduler() {
  setRepeating(CHECK_MS, [] {
    try {
      const auto libraries = libraryIds();
      for (const char* type : {"scan", "tag", "hash"})
        for (const i64 id : libraries) checkSchedule(type, id);
      for (const char* type : {"cleanup", "backup"}) checkSchedule(type, {});
    } catch (const std::exception& err) {
      logError(std::string("[job-scheduler] could not check the schedules: ") + err.what());
    }
  });
}

}  // namespace sakuya
