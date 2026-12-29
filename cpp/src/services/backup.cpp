#include <algorithm>
#include <chrono>
#include <format>

#include "app/config.hpp"
#include "app/settings.hpp"
#include "core/db.hpp"
#include "core/lock.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

/** sakuya-<time>.db */
bool isBackup(const std::string& name) {
  const std::string start = "sakuya-", end = ".db";
  return name.size() > start.size() + end.size() && startsWith(name, start) && endsWith(name, end) &&
         name.find_first_not_of("0123456789TZ-", start.size()) == name.size() - end.size();
}

std::string pathAt(i64 ms) {
  using namespace std::chrono;
  const sys_time<seconds> second = floor<seconds>(sys_time<milliseconds>(milliseconds(ms)));
  return joinPath(backupsDir(), std::format("sakuya-{:%Y-%m-%dT%H-%M-%S}-{:03}Z.db", second, ms % 1000));
}

}  // namespace

std::string backupsDir() { return joinPath(app().dataDir, "backups"); }

Json listBackups() {
  std::vector<std::string> names;
  if (exists(backupsDir()))
    for (const auto& entry : listDir(backupsDir()))
      if (isBackup(entry.name)) names.push_back(entry.name);
  // The name carries the time, so it orders right even after a copy has changed the file's date.
  std::sort(names.rbegin(), names.rend());
  Json out = Json::array();
  for (const auto& name : names)
    if (const auto stat = statFile(joinPath(backupsDir(), name)))
      out.push_back({{"name", name}, {"sizeBytes", stat->size}, {"createdAt", stat->roundedMtime()}});
  return out;
}

std::string runBackup(i64 now) {
  std::string file = pathAt(now);
  while (exists(file)) file = pathAt(++now);
  // Under its real name only once it is whole: a full disk or a crash must not leave half a file that looks
  // like a backup.
  const std::string part = file + ".part";
  try {
    Unlocked copying;
    makeDirs(backupsDir());
    removeFile(part);
    // On a connection of its own, which sees one moment of the database while everyone else goes on.
    Db(app().dbPath, true).run("VACUUM INTO ?", part);
    syncToDisk(part);
    renameFile(part, file);
  } catch (const std::exception& err) {
    removeAll(part);
    throw std::runtime_error("Backup to " + file + " failed: " + err.what());
  }
  const Json all = listBackups();
  for (std::size_t i = std::size_t(backupKeep()); i < all.size(); i++) removeAll(joinPath(backupsDir(), all[i]["name"].get<std::string>()));
  return file;
}

Json enqueueBackupJob() {
  return enqueueJob("backup", "Back up database", [](JobHandle&) { return "Completed. Backup written to " + runBackup() + "."; }, std::nullopt, "backup");
}

}  // namespace sakuya
