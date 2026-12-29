#include "app/storage.hpp"

#include <algorithm>
#include <unordered_set>

#include "core/paths.hpp"
#ifdef __linux__
#include <fcntl.h>
#include <unistd.h>
#endif

namespace sakuya {
namespace fs = std::filesystem;
namespace {

/**
 * Columns holding an absolute path that can point inside the data folder. Folders come before media: the
 * trigger that keeps the search index looks up the folder a file's new path is in.
 */
constexpr std::pair<const char*, const char*> PATH_COLUMNS[] = {
    {"folders", "path"},          {"media", "path"},          {"libraries", "custom_image_path"}, {"download_cookies", "stored_path"},
    {"download_batches", "folder_path"}, {"download_files", "path"}, {"trash", "original_path"},         {"trash", "restoring_to"},
};

/** In every folder a move may delete. Without it, one of those names is somebody else's folder. */
constexpr const char* MARKER = ".sakuya-move";

std::string stagingFor(const std::string& dir) { return resolvePath(dir) + ".partial"; }
std::string movedAside(const std::string& dir) { return resolvePath(dir) + ".moved"; }
void mark(const std::string& dir) { writeFile(joinPath(dir, MARKER), ""); }

/** Kept, in case it is wanted after all. */
bool setLogAside(const std::string& dbFile) {
  if (!exists(dbFile + "-wal")) return false;
  renameFile(dbFile + "-wal", dbFile + "-wal.replaced");
  removeAll(dbFile + "-shm");
  return true;
}

/** Move everything in `from` into `to` by renames, the database last. Both are on one file system. */
void moveInto(const std::string& from, const std::string& to) {
  if (!exists(to)) return renameFile(from, to);
  auto entries = listDir(from);
  std::stable_partition(entries.begin(), entries.end(), [](const DirEntry& e) { return e.name != "tbge.db"; });
  for (const auto& entry : entries) {
    const auto src = joinPath(from, entry.name), dst = joinPath(to, entry.name);
    if (entry.isDir) moveInto(src, dst);
    else renameFile(src, dst);
  }
  removeAll(from);
}

/**
 * A folder with all it holds. std::filesystem::copy gives a folder its mode before filling it, and so fails
 * on a read-only one.
 */
void copyTree(const fs::path& from, const fs::path& to, fs::copy_options existing) {
  std::error_code ignored;
  fs::create_directory(to);
  for (const auto& entry : fs::directory_iterator(from)) {
    const auto dst = to / entry.path().filename();
    if (entry.is_symlink()) {
      if (fs::exists(fs::symlink_status(dst))) {
        if (existing == fs::copy_options::skip_existing) continue;
        fs::remove_all(dst);
      }
      fs::copy_symlink(entry.path(), dst);
    } else if (entry.is_directory()) {
      copyTree(entry.path(), dst, existing);
    } else if (entry.is_regular_file()) {
      fs::copy_file(entry.path(), dst, existing);
    }
  }
  fs::permissions(to, fs::status(from).permissions(), ignored);
}

void discard(const std::string& dir) {
  if (const auto stat = statFile(dir, true); stat && !stat->isLink)
    for (const auto& entry : listDir(dir))
      if (entry.name != MARKER) fs::remove_all(P(joinPath(dir, entry.name)));
  // Last, so that one cut short here is still known to be ours at the next start.
  removeAll(joinPath(dir, MARKER));
  fs::remove_all(P(dir));
}

/** Put the finished copy in the place of `to`, never leaving there a folder without its database. */
void takePlace(const std::string& staging, const std::string& to) {
  if (!exists(to)) {
    renameFile(staging, to);
  } else {
    copyTree(P(to), P(staging), fs::copy_options::skip_existing);
    const std::string aside = movedAside(to);
    try {
      renameFile(to, aside);
    } catch (const fs::filesystem_error&) {
      return moveInto(staging, to);  // the folder itself can't be renamed: a mount point, or in use on Windows
    }
    renameFile(staging, to);
    mark(aside);
    clearMoveLeftovers({to});
  }
  removeAll(joinPath(to, MARKER));
}

}  // namespace

int relocatePaths(Db& db, const std::string& from, const std::string& to) {
  const std::string prefix = resolvePath(from) + SEP;
  const std::string target = resolvePath(to) + SEP;
  int changed = 0;
  db.transaction([&] {
    for (const auto& [table, column] : PATH_COLUMNS) {
      const std::string col = column;
      // IGNORE: a path another row already has stays, as failing here would keep Sakuya from starting.
      changed += int(db.rows("UPDATE OR IGNORE " + std::string(table) + " SET " + col + " = ?1 || substr(" + col +
                                 ", length(?2) + 1) WHERE substr(" + col + ", 1, length(?2)) = ?2 RETURNING 1",
                             target, prefix)
                         .size());
    }
  });
  return changed;
}

void relocateMovedUploads(Db& db, const std::string& dataDir) {
  const std::string uploads = joinPath(resolvePath(dataDir), "uploads");
  std::unordered_set<std::string> checked;
  // The old data folder is read off an upload that is missing where the row says and present in ours.
  for (const auto& path : db.strings("SELECT path FROM media WHERE source = 'upload'")) {
    const std::string dir = dirname(path);
    if (dir == uploads || basename(dir) != "uploads" || checked.contains(dir)) continue;
    if (exists(path) || !exists(joinPath(uploads, basename(path)))) continue;
    checked.insert(dir);
    const int changed = relocatePaths(db, dirname(dir), dataDir);
    logInfo("[sakuya] the data folder moved from " + dirname(dir) + ": updated " + std::to_string(changed) + " stored paths");
  }
}

/*
 * Restoring a backup is copying it over the database. After a crash or a kill the log of the old database
 * is still next to it, and SQLite would write that into the backup: the changes come back, or the file
 * ends up corrupt. Two things tell that log apart. A backup, written by VACUUM INTO, is not in WAL mode
 * (1 in the header), and the database in use is (2) from its first checkpoint on. And the backup was put
 * there after the last write to the log.
 */
void dropForeignLog(const std::string& dbPath) {
  if (!exists(dbPath)) return;
  const std::string dbFile = S(fs::canonical(P(dbPath)));  // SQLite keeps the log next to the file a link points to
  const auto log = statFile(dbFile + "-wal");
  const auto db = statFile(dbFile);
  if (!log || !db || db->ctimeMs < log->ctimeMs) return;
  const std::string header = readHead(dbFile, 20);
  if (header.size() < 20 || header[18] != 1) return;
  try {
    setLogAside(dbFile);
  } catch (const std::exception& err) {
    throw std::runtime_error(dbFile + " is a restored backup, but " + dbFile +
                             "-wal still holds changes of the database it replaced and can't be moved away (" + err.what() +
                             "). Delete that file, then start again");
  }
  logInfo("Found a restored backup. The last changes of the database it replaced are now in " + dbFile + "-wal.replaced");
}

void clearMoveLeftovers(const std::vector<std::string>& dirs) {
  for (const auto& dir : dirs)
    for (const auto& leftover : {stagingFor(dir), movedAside(dir)}) {
      if (!exists(joinPath(leftover, MARKER))) continue;
      try {
        discard(leftover);
      } catch (const std::exception& err) {
        logWarn("[sakuya] could not delete " + leftover + ", which is no longer used: " + err.what());
      }
    }
}

/*
 * Copy-then-delete rather than rename: home and the program often sit on different file systems. The copy
 * is built next to the target and moved into place once complete, because the target's existence alone
 * decides which data folder the next start uses. For the same reason the original is renamed out of the
 * way before it is deleted: half of it left in the home folder would open as an empty library.
 */
void migrateDataDir(const std::string& from, const std::string& to) {
  if (resolvePath(from) == resolvePath(to)) throw std::runtime_error("Source and target are the same folder");
  if (exists(joinPath(to, "tbge.db"))) throw std::runtime_error(to + " already holds a Sakuya database");
  clearMoveLeftovers({from, to});
  setLogAside(joinPath(to, "tbge.db"));  // the database it belonged to is not there: see above
  const std::string staging = stagingFor(to), aside = movedAside(from);
  std::vector<std::string> mustBeFree = {staging, aside};
  if (exists(to)) mustBeFree.push_back(movedAside(to));
  for (const auto& dir : mustBeFree)
    if (exists(dir)) throw std::runtime_error(dir + " already exists. Rename or delete it, then try again");

  makeDirs(staging);
  mark(staging);
  try {
    copyTree(P(from), P(staging), fs::copy_options::overwrite_existing);
    const std::string src = joinPath(from, "tbge.db");
    if (exists(src)) {
      const std::string copy = joinPath(staging, "tbge.db");
      const auto a = statFile(src), b = statFile(copy);
      if (!a || !b || a->size != b->size)
        throw std::runtime_error("Copy verification failed — the original folder was left untouched");
      Db db(copy);
      relocatePaths(db, from, to);
      db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
    }
#ifdef __linux__
    // Best effort, for a power cut right after the original is gone.
    if (const int fd = ::open(staging.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); fd >= 0) {
      syncfs(fd);
      ::close(fd);
    }
#endif
    takePlace(staging, to);
  } catch (...) {
    clearMoveLeftovers({to});
    throw;
  }
  mark(from);
  renameFile(from, aside);
  clearMoveLeftovers({from});
}

}  // namespace sakuya
