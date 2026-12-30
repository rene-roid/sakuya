#include <regex>

#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerBackupRoutes, registerSystemRoutes});
  return a;
}
std::string dir() { return at("backups"); }
Json backupNow() {
  const Reply res = api().send("POST", "/api/backups");
  CHECK_EQ(res.status, 202);
  CHECK_EQ(res.json()["type"], "backup");
  return waitForJob(res.json()["id"].get<i64>());
}
Json list() { return api().get("/api/backups").json(); }
bool due(i64 now) {
  Locked lock;
  return checkSchedule("backup", {}, now);
}
}  // namespace

TEST("a backup opens as a database with the same media count") {
  const i64 library = addLibrary("backup");
  for (int i = 0; i < 25; i++) addMedia(library, "/nowhere/backup-" + std::to_string(i) + ".png");
  CHECK_EQ(list()["backups"], Json::array());
  const Json job = backupNow();
  CHECK_EQ(job["status"], "done");
  std::smatch match;
  const std::string log = job["log"].get<std::string>();
  CHECK(std::regex_match(log, match, std::regex("Completed\\. Backup written to (.+)\\.")));
  const std::string file = match[1];
  CHECK_EQ(dirname(file), dir());
  CHECK(std::regex_match(basename(file), std::regex("sakuya-\\d{4}-\\d\\d-\\d\\dT\\d\\d-\\d\\d-\\d\\d-\\d{3}Z\\.db")));
  {
    Db copy(file, true);
    CHECK_EQ(copy.count("SELECT COUNT(*) FROM media"), 25);
  }
  const Json now = list();
  CHECK_EQ(Json({now["keep"], now["dir"], now["backups"].size()}), Json({7, dir(), 1}));
  CHECK_EQ(Json({now["backups"][0]["name"], now["backups"][0]["sizeBytes"]}), Json({basename(file), statFile(file)->size}));
  CHECK(std::abs(now["backups"][0]["createdAt"].get<i64>() - nowMs()) < 60'000);
}

TEST("only the newest are kept, as many as the setting says") {
  CHECK_EQ(api().send("PATCH", "/api/settings", {{"backup_keep", "3"}}).status, 200);
  writeFile(joinPath(dir(), "sakuya-mine.db"), "not one of ours");
  const std::string first = list()["backups"][0]["name"].get<std::string>();
  for (int i = 0; i < 4; i++) CHECK_EQ(backupNow()["status"], "done");
  Json names = pluck(list()["backups"], "name");
  CHECK_EQ(names.size(), 3);
  CHECK(!contains(dump(names), first));
  // Newest first, and the files on disk are exactly those listed.
  names.push_back("sakuya-mine.db");
  CHECK_EQ(sorted(names), namesIn(dir()));
  removeFile(joinPath(dir(), "sakuya-mine.db"));
  api().send("PATCH", "/api/settings", {{"backup_keep", "7"}});
  for (int i = 0; i < 6; i++) backupNow();
  CHECK_EQ(namesIn(dir()).size(), 7);
}

TEST("a backup into a read-only folder fails with the path and leaves no partial file") {
  if (isRoot()) return;
  const Json before = namesIn(dir());
  {
    const Mode readOnly(dir(), 0555);
    const Json job = backupNow();
    CHECK_EQ(job["status"], "error");
    CHECK(contains(job["log"].get<std::string>(), "Backup to " + joinPath(dir(), "sakuya-")));
  }
  CHECK_EQ(namesIn(dir()), before);
  CHECK_EQ(api().get("/api/health").json(), Json({{"ok", true}}));
}

TEST("a scheduled backup is daily until changed, and runs once per interval measured from the newest file") {
  CHECK_EQ(api().get("/api/job-schedules").json()["globals"]["backup"], Json({{"mode", "interval"}, {"intervalMinutes", 1440}}));
  constexpr i64 HOUR = 3'600'000;
  const i64 newest = list()["backups"][0]["createdAt"].get<i64>();
  // As if the server had restarted an hour after the last backup: not due yet.
  CHECK(!due(newest + HOUR));
  CHECK(due(newest + 24 * HOUR));
  // The attempt counts, so the next check inside the same interval does not start another.
  CHECK(!due(newest + 25 * HOUR));
  CHECK_EQ(api().send("PATCH", "/api/job-schedules", {{"jobType", "backup"}, {"libraryId", nullptr}, {"mode", "off"}, {"intervalMinutes", 0}}).status, 200);
  CHECK(!due(newest + 100 * HOUR));
}

TEST("run-now starts a backup job by name") {
  waitUntil([] { return !db().getInt("SELECT 1 FROM jobs WHERE status IN ('queued', 'running')"); });
  const Json before = sqlOne("SELECT MAX(id) FROM jobs");
  CHECK_EQ(api().send("POST", "/api/jobs/run-now", {{"scope", "global"}, {"jobType", "backup"}}).status, 200);
  const i64 job = sqlOne("SELECT id FROM jobs WHERE type = 'backup' ORDER BY id DESC LIMIT 1").get<i64>();
  CHECK(job > before);
  CHECK_EQ(waitForJob(job)["status"], "done");
}
