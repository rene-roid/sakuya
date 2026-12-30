#include <algorithm>
#include <cstdlib>
#include <thread>

#include "app/config.hpp"
#include "app/database.hpp"
#include "app/enums.hpp"
#include "app/jobs.hpp"
#include "app/settings.hpp"
#include "app/storage.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "core/validate.hpp"
#include "routes/routes.hpp"
#include "services/downloads.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

// --- Settings ---------------------------------------------------------------------------------------------

/** What a setting accepts. Most are switches: '0' or '1'. */
bool isValid(std::string_view key, const std::string& value) {
  auto between = [&](i64 min, i64 max) {
    const auto n = parseDigits(value);
    return n && *n >= min && *n <= max;
  };
  if (key == "ui_style") return value == "glass" || value == "classic";
  if (key == "accent_color")
    return value.size() == 7 && value[0] == '#' && value.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos;
  if (key == "confidence_threshold" || key == "confidence_threshold_character") return between(MIN_THRESHOLD, 100);
  if (key == "downloader_concurrency") return between(1, 8);
  if (key == "backup_keep") return between(1, 1000);
  return value == "0" || value == "1";
}

/** All but the tagger, which /api/tagger/select changes, as that also drops the downloaded model. */
bool isEditable(const std::string& key) {
  return key != "tagger_model" && std::any_of(SETTING_DEFAULTS.begin(), SETTING_DEFAULTS.end(), [&](const auto& d) { return key == d.first; });
}

void updateSettings(Request& req, Response& res) {
  const Input in(req.body());
  std::vector<std::pair<std::string, std::string>> changes;
  for (const auto& [key, _] : req.body().items()) changes.emplace_back(key, in.text(key));
  // All checked first, so a refused request changes nothing. A value nothing understands would look saved
  // and do nothing.
  for (const auto& [key, _] : changes)
    if (!isEditable(key)) return res.error(400, "Setting not editable: " + key);
  for (const auto& [key, value] : changes)
    if (!isValid(key, value)) return res.error(400, "Invalid value for " + key + ": " + value);
  for (const auto& [key, value] : changes) {
    if (key == "gifs_as_videos" && value != getSetting(key)) enqueueGifReclassifyJob(value == "1");
    setSetting(key, value);
  }
  res.json(getAllSettings());
}

// --- The installation -------------------------------------------------------------------------------------

/** Thumbnails lie directly in their folder, one file per item: too many to look at while holding the lock. */
i64 dirSize(const std::string& dir) {
  Unlocked files;
  i64 total = 0;
  try {
    for (const auto& entry : listDir(dir))
      if (const auto stat = statFile(joinPath(dir, entry.name))) total += stat->size;
  } catch (const std::exception&) {
    // Not there yet.
  }
  return total;
}

void systemInfo(Request&, Response& res) {
  Json media = db().rowOrNull("SELECT COUNT(*) AS c, COALESCE(SUM(size_bytes), 0) AS b FROM media");
  const auto file = statFile(app().dbPath);
  res.json({{"version", SAKUYA_VERSION},
            {"mediaCount", media["c"]},
            {"mediaBytes", media["b"]},
            {"dbBytes", file ? file->size : 0},
            {"thumbBytes", dirSize(app().thumbsDir)},
            {"installKind", installKind()}});
}

/** Which folder is in use is decided once at the start, so moving it ends the server. */
void exitSoon(int code) {
  std::thread([code] {
    sleepMs(200);  // time for the answer to leave
    std::_Exit(code);
  }).detach();
}

void moveDataDir(Request& req, Response& res) {
  const App& a = app();
  const std::string target = Input(req.body()).oneOf("target", {"home", "local"});
  if (!a.dataDirPinned.empty())
    return res.error(400, a.dataDirPinned == "desktop" ? "The desktop app always keeps its data in the home folder."
                                                       : "server.dataDir is set in sakuya.config.json — change it there instead.");
  const std::string to = target == "home" ? a.homeDataDir : a.localDataDir;
  if (to == a.dataDir) return res.error(400, "Data is already stored there.");
  // Downloads and encoders would go on writing to the old folder, and outlive the restart. A query still
  // under way fails once the database is closed, and the restart settles it.
  killChildren();
  releaseModels();
  db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
  db().close();
  try {
    migrateDataDir(a.dataDir, to);
  } catch (...) {
    // The new folder is only put in place once complete, so a restart picks up the untouched old one.
    exitSoon(1);
    throw;
  }
  res.json({{"movedTo", to}});
  exitSoon(0);
}

void clearThumbnails(Request&, Response& res) {
  i64 removed = 0;
  {
    Unlocked files;
    for (const auto& entry : listDir(app().thumbsDir)) {
      removeAll(joinPath(app().thumbsDir, entry.name));
      removed++;
    }
  }
  // Sprites lie in the same folder; without this they would never be made again.
  db().run("UPDATE media SET sprite_frames = NULL, sprite_at = NULL WHERE sprite_frames IS NOT NULL");
  res.json({{"removed", removed}});
}

// --- Schedules --------------------------------------------------------------------------------------------

void listSchedules(Request&, Response& res) {
  Json globals = Json::object(), perLibrary = Json::object();
  for (Cursor c = db().query("SELECT job_type, library_id, mode, interval_minutes, use_global FROM job_schedules"); c.next();) {
    Json schedule = {{"mode", c.s(2)}, {"intervalMinutes", c.i(3)}};
    if (c.isNull(1)) {
      globals[c.s(0)] = std::move(schedule);
      continue;
    }
    schedule["useGlobal"] = c.i(4) == 1;
    perLibrary[std::to_string(c.i(1))][c.s(0)] = std::move(schedule);
  }
  if (!globals.contains("backup")) globals["backup"] = resolveSchedule("backup", std::nullopt);
  res.json({{"globals", std::move(globals)}, {"perLibrary", std::move(perLibrary)}});
}

void updateSchedule(Request& req, Response& res) {
  const Input in(req.body());
  const std::string jobType = in.oneOf("jobType", SAKUYA_SCHEDULE_JOB_TYPES);
  const auto libraryId = in.isNull("libraryId") ? std::nullopt : in.maybeInteger("libraryId", {.min = 1});
  const auto mode = in.maybeOneOf("mode", SAKUYA_SCHEDULE_MODES);
  const auto minutes = in.maybeInteger("intervalMinutes", {.min = 0});
  const auto useGlobal = in.maybeBoolean("useGlobal");
  // No upsert: SQLite takes every NULL in a unique index for a different one, and a global schedule has a
  // NULL library. IS matches it.
  if (!db().run("UPDATE job_schedules SET mode = COALESCE(?, mode), interval_minutes = COALESCE(?, interval_minutes),"
                " use_global = COALESCE(?, use_global) WHERE job_type = ? AND library_id IS ?",
                mode, minutes, useGlobal, jobType, libraryId))
    db().run("INSERT INTO job_schedules (job_type, library_id, mode, interval_minutes, use_global) VALUES (?, ?, ?, ?, ?)", jobType, libraryId,
             mode.value_or("off"), minutes.value_or(0), useGlobal.value_or(false));
  res.json({{"ok", true}});
}

// --- Jobs -------------------------------------------------------------------------------------------------

void streamJobs(Request&, Response& res) {
  EventStream stream = res.events();
  stream.send({{"type", "snapshot"}, {"jobs", listJobs()}});
  const int job = jobEvents().on([stream](const Json& row) mutable { stream.send({{"type", "job"}, {"job", row}}); });
  // Every page says when a download ends. Sent here, so that only the downloader's own page needs a second
  // stream: a browser allows six connections per server.
  const int item = downloadItemEvents().on([stream](const Json& row) mutable {
    if (row["status"] == "done" || row["status"] == "error") stream.send({{"type", "download"}, {"item", row}});
  });
  stream.onClose([job, item] {
    jobEvents().off(job);
    downloadItemEvents().off(item);
  });
}

void runNow(Request& req, Response& res) {
  const Input in(req.body());
  std::optional<i64> libraryId;
  if (in.raw("scope") != "global") {
    if (!in.raw("scope").is_object()) Input::fail("scope", "Expected \"global\" or a library");
    libraryId = Input(in.raw("scope")).integer("libraryId");
  }
  const int started = runAllNow(libraryId, in.maybeOneOf("jobType", SAKUYA_SCHEDULE_JOB_TYPES));
  res.json({{"ok", true}, {"started", started}});
}

}  // namespace

void registerSystemRoutes(Router& router) {
  router.get("/api/settings", [](Request&, Response& res) { res.json(getAllSettings()); });
  router.patch("/api/settings", updateSettings);

  router.get("/api/system", systemInfo);
  router.get("/api/system/storage", [](Request&, Response& res) {
    const App& a = app();
    res.json({{"current", a.dataDir},
              {"home", a.homeDataDir},
              {"local", a.localDataDir},
              {"usingHome", a.dataDir == a.homeDataDir},
              {"locked", a.dataDirPinned.empty() ? Json(nullptr) : Json(a.dataDirPinned)}});
  });
  router.post("/api/system/storage/migrate", moveDataDir);
  router.post("/api/system/clear-thumbnails", clearThumbnails);
  router.post("/api/system/reclassify-gifs", [](Request&, Response& res) { res.json(enqueueGifReclassifyJob(gifsAsVideos())); });
  router.post("/api/system/regenerate-thumbnails", [](Request&, Response& res) {
    enqueueBulkThumbnailRegenerate();
    res.json({{"ok", true}});
  });
  router.post("/api/system/transcode-videos", [](Request&, Response& res) {
    enqueueBulkTranscodeCheck();
    res.json({{"ok", true}});
  });
  router.post("/api/system/cleanup", [](Request&, Response& res) { res.json(performCleanup()); });

  router.get("/api/job-schedules", listSchedules);
  router.patch("/api/job-schedules", updateSchedule);

  router.get("/api/jobs", [](Request&, Response& res) { res.json(listJobs()); });
  router.get("/api/jobs/stream", streamJobs);
  router.post("/api/jobs/run-now", runNow);
}

}  // namespace sakuya
