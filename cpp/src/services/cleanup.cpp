#include "app/config.hpp"
#include "app/database.hpp"
#include "core/lock.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

constexpr i64 DAY = 86'400'000;
/**
 * How long finished jobs and the logs of finished downloads are kept. By age and not as soon as they finish:
 * the page of a finished download still shows its log.
 */
constexpr int RETENTION_DAYS = 14;
/**
 * An encoder writes its .part the whole time it runs, so one untouched for a day belongs to a process that
 * was killed, and nothing will ever rename or remove it.
 */
constexpr i64 STALE_PART_MS = DAY;

/**
 * Delete files named by the id of an item that is gone, and stale .part files. An orphaned transcode is often
 * hundreds of megabytes.
 */
int removeOrphans(const std::string& dir, const std::vector<std::string>& endings, i64 now) {
  std::vector<std::string> stale;
  std::vector<std::pair<i64, std::string>> made;
  {
    Unlocked looking;
    if (!exists(dir)) return 0;
    for (const auto& entry : listDir(dir)) {
      const auto dot = entry.name.find('.');
      const auto id = parseDigits(std::string_view(entry.name).substr(0, dot));
      if (!id || dot == std::string::npos) continue;
      const std::string file = joinPath(dir, entry.name), ending = entry.name.substr(dot);
      if (endsWith(ending, ".part") && ending != ".part") {
        const auto stat = statFile(file);
        if (stat && stat->mtimeMs < now - STALE_PART_MS) stale.push_back(file);
      } else {
        for (const auto& e : endings)
          if (ending == e) made.emplace_back(*id, file);
      }
    }
  }
  // Read after the files were listed: a row is there before its files are, so one added since can't lose them.
  std::unordered_set<i64> live;
  for (auto c = db().query("SELECT id FROM media"); c.next();) live.insert(c.i(0));
  for (auto& [id, file] : made)
    if (!live.contains(id)) stale.push_back(std::move(file));
  Unlocked deleting;
  for (const auto& file : stale) removeAll(file);
  return int(stale.size());
}

}  // namespace

Json performCleanup(i64 now) {
  const i64 cutoff = now - RETENTION_DAYS * DAY;
  const int thumbs = removeOrphans(app().thumbsDir, {".webp", ".sprite.webp"}, now);
  const int transcodes = removeOrphans(app().transcodesDir, {".mp4"}, now);

  // A piece at a time: counting every tag of a big library over all its links takes seconds.
  constexpr i64 PIECE = 2000;
  const i64 lastTag = db().count("SELECT MAX(id) FROM tags");
  i64 counts = 0;
  for (i64 from = 0; from <= lastTag; from += PIECE) {
    counts += db().run(
        "UPDATE tags SET usage_count = (SELECT COUNT(*) FROM media_tags WHERE media_tags.tag_id = tags.id) WHERE id >= ? AND id < ?", from,
        from + PIECE);
    yieldLock();
  }
  const i64 jobs = db().run("DELETE FROM jobs WHERE status IN ('done', 'error') AND created_at < ?", cutoff);
  // By when the download finished, so one that has been going for long keeps its whole log.
  const i64 logs = db().run(
      "DELETE FROM download_logs WHERE item_id IN ("
      " SELECT id FROM download_items WHERE status IN ('done', 'error', 'skipped') AND updated_at < ?)",
      cutoff);
  const Json trash = purgeTrash(now);
  return {{"removedThumbs", thumbs}, {"removedTranscodes", transcodes}, {"resetTagCounts", counts},
          {"prunedJobs", jobs},      {"prunedDownloadLogs", logs},      {"purgedTrash", trash["removed"]}};
}

Json enqueueCleanupJob() {
  return enqueueJob("cleanup", "Cleanup orphan data", [](JobHandle& job) {
    job.update({.log = "Cleaning up orphan thumbnails, transcodes, tag counts and old history…"});
    const Json r = performCleanup();
    const auto n = [&](const char* key) { return dump(r[key]); };
    return "Removed " + n("removedThumbs") + " orphan thumbnails and " + n("removedTranscodes") + " orphan transcodes, recomputed usage count for " +
           n("resetTagCounts") + " tags, pruned " + n("prunedJobs") + " finished jobs and " + n("prunedDownloadLogs") +
           " download log lines older than " + std::to_string(RETENTION_DAYS) + " days, and purged " + n("purgedTrash") +
           " trash items older than " + std::to_string(TRASH_RETENTION_DAYS) + " days.";
  });
}

}  // namespace sakuya
