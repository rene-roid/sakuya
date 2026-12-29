#include "app/jobs.hpp"
#include "app/settings.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
/** Replace the schedule of a job type; no library is the global default. */
void schedule(const std::string& type, std::optional<i64> library, const std::string& mode, bool useGlobal = false) {
  sqlRun("DELETE FROM job_schedules WHERE job_type = ? AND library_id IS ?", type, library);
  sqlRun("INSERT INTO job_schedules (job_type, library_id, mode, interval_minutes, use_global) VALUES (?, ?, ?, ?, ?)", type, library, mode,
         mode == "interval" ? 60 : 0, useGlobal);
}
Json resolved(const std::string& type, std::optional<i64> library = {}) {
  Locked lock;
  return resolveSchedule(type, library);
}
Json says(const char* mode, int minutes) { return {{"mode", mode}, {"intervalMinutes", minutes}}; }

/**
 * A library with one attached folder. `addUnhashed` adds a picture the way a row from before perceptual
 * hashing looks: unchanged on disk, so a scan skips it, but with no hash.
 */
struct Library {
  i64 id;
  std::string dir;
  int count = 0;
  explicit Library(const std::string& name) : id(addLibrary(name)), dir(at(name)) { attach(id, dir); }
  std::string write() {
    const std::string file = joinPath(dir, std::to_string(count) + ".png");
    writePng(file, "#" + toHex(std::string(1, char(count++ * 40))) + "8809", 16, 16);
    return file;
  }
  void index(const std::string& file) const {
    const auto stat = statFile(file);
    const i64 media = addMedia(id, file, {.size = stat->size});
    sqlRun("UPDATE media SET mtime = ?, thumbnail_path = ? WHERE id = ?", stat->roundedMtime(), file, media);
  }
  void addUnhashed() { index(write()); }
  void afterScan() const {
    Locked lock;
    dispatchAfterScan(id);
  }
  void settle() const {
    waitUntil([&] { return !db().getInt("SELECT 1 FROM jobs WHERE library_id = ? AND status IN ('queued', 'running')", id); });
  }
  Json jobs(const char* type) const { return pluck(sqlAll("SELECT status FROM jobs WHERE library_id = ? AND type = ?", id, type), "status"); }
  Json unhashed() const { return sqlOne("SELECT COUNT(*) FROM media WHERE library_id = ? AND perceptual_hash IS NULL", id); }
  int runNow(const std::optional<std::string>& type = {}) const {
    Locked lock;
    return runAllNow(id, type);
  }
};
}  // namespace

TEST("a fresh database tags and hashes after each scan, backs up daily, and schedules nothing else") {
  CHECK_EQ(resolved("backup"), says("interval", 1440));
  CHECK_EQ(resolved("scan"), says("off", 0));
  CHECK_EQ(resolved("tag")["mode"], "after-scan");
  CHECK_EQ(resolved("hash")["mode"], "after-scan");
  CHECK_EQ(resolved("cleanup")["mode"], "off");
}

TEST("a library's own schedule wins over the global, unless it has none or follows it") {
  schedule("scan", {}, "interval");
  schedule("scan", 777, "off", true);
  schedule("scan", 778, "after-scan");
  CHECK_EQ(resolved("scan", 776), says("interval", 60));
  CHECK_EQ(resolved("scan", 777), says("interval", 60));
  CHECK_EQ(resolved("scan", 778), says("after-scan", 0));
  schedule("scan", {}, "off");
}

TEST("a scan hashes the images it found without a hash") {
  Library lib("scan-hashes");
  lib.addUnhashed();
  lib.addUnhashed();
  scan(lib.id);
  lib.settle();
  CHECK_EQ(lib.unhashed(), 0);
  CHECK_EQ(lib.jobs("hash"), Json::array({"done"}));
}

TEST("a follow-up queued while the last one waits joins it and covers all") {
  Library lib("hash-joins");
  const std::string files[] = {lib.write(), lib.write(), lib.write()};
  {
    Locked lock;
    for (const auto& file : files) {
      lib.index(file);
      lib.afterScan();
    }
  }
  lib.settle();
  CHECK_EQ(lib.unhashed(), 0);
  // The first may have been picked to start at once; the other two share the one that waits.
  CHECK(lib.jobs("hash").size() <= 2);
}

TEST("nothing to hash queues no job, nor does hashing that is off or on its own interval") {
  Library none("hash-nothing");
  none.afterScan();
  CHECK_EQ(none.jobs("hash"), Json::array());
  for (const std::string mode : {"off", "interval"}) {
    Library lib("hash-" + mode);
    schedule("hash", lib.id, mode);
    lib.addUnhashed();
    lib.afterScan();
    lib.settle();
    CHECK_EQ(lib.jobs("hash"), Json::array());
    CHECK_EQ(lib.unhashed(), 1);
  }
}

TEST("AI tagging waits for the model instead of queuing a job that would fail") {
  {
    Locked lock;
    setSetting("ai_tagging_enabled", "1");
  }
  Library lib("tag-no-model");
  lib.addUnhashed();
  lib.afterScan();
  lib.settle();
  CHECK_EQ(lib.jobs("tag"), Json::array());
}

TEST("run-now runs a type asked for by name whatever its mode, and says how many it started") {
  Library lib("run-now-hash");
  schedule("hash", lib.id, "off");
  CHECK_EQ(lib.runNow("hash"), 0);
  lib.addUnhashed();
  CHECK_EQ(lib.runNow("hash"), 1);
  lib.settle();
  CHECK_EQ(lib.unhashed(), 0);
}

TEST("\"run all\" for a library leaves after-scan and off jobs to the scan, and skips a scan that is off") {
  Library lib("run-now-all");
  schedule("scan", lib.id, "off");
  lib.addUnhashed();
  CHECK_EQ(lib.runNow(), 0);
  schedule("scan", lib.id, "interval");
  CHECK_EQ(lib.runNow(), 1);
  lib.settle();
  CHECK_EQ(lib.jobs("scan"), Json::array({"done"}));
  CHECK_EQ(lib.unhashed(), 0);  // hashed by the scan's follow-up
}

TEST("an interval counts from the last run, whenever the server was started") {
  constexpr i64 HOUR = 3'600'000;
  Library lib("interval");
  schedule("scan", lib.id, "interval");  // every 60 minutes
  const i64 now = nowMs();
  const auto due = [&](i64 when) {
    Locked lock;
    return checkSchedule("scan", lib.id, when);
  };
  CHECK(due(now));  // never ran
  lib.settle();
  CHECK(!due(now + HOUR / 2));
  // Run by hand in between: the hour starts again from there.
  sqlRun("INSERT INTO jobs (type, label, library_id, status, created_at, updated_at) VALUES ('scan', 'by hand', ?, 'done', ?, 0)", lib.id, now + HOUR / 2);
  CHECK(!due(now + HOUR));
  CHECK(due(now + 2 * HOUR));
  lib.settle();
  schedule("scan", lib.id, "off");
  CHECK(!due(now + 9 * HOUR));
}
