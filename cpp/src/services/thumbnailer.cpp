#include <format>

#include "app/config.hpp"
#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "lib/phash.hpp"
#include "lib/sharedRuns.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

/** One frame as webp: for videos, and for pictures libvips can't read. */
void frameToWebp(const std::string& source, const std::string& dest, double seconds) {
  // One thread: a single frame gains nothing from more, and a bulk job would take every core with them.
  std::vector<std::string> args = {"-y", "-threads", "1", "-ss", std::format("{:.2f}", seconds)};
  args.insert(args.end(), localOnly().begin(), localOnly().end());
  args.insert(args.end(), {"-i", source, "-frames:v", "1", "-vf", "scale=512:-2", "-f", "webp", dest});
  run(ffmpegPath(), args);
  if (!exists(dest)) throw std::runtime_error("ffmpeg did not produce an output file");
}

void imageThumbnail(const std::string& source, const std::string& dest) {
  try {
    ImageOptions box;
    box.width = box.height = 512;
    box.withoutEnlargement = true;
    Image::open(source, box).saveWebp(dest, 80);
  } catch (const std::exception&) {
    // ffmpeg reads far more formats.
    frameToWebp(source, dest, 0);
  }
}

/** For everything and for a selection. */
Json regenerateJob(const std::string& label, const std::vector<i64>& ids, std::optional<i64> libraryId = {}) {
  const std::size_t count = ids.size();
  // Keyed on what it covers, so asking twice while the first waits doesn't regenerate everything twice.
  const std::string key = "thumbnail:" + std::to_string(count) + ":" + std::to_string(std::hash<std::string>{}(joinIds(ids)));
  return enqueueJob("thumbnail", label, [ids, count](JobHandle& job) {
    job.update({.total = i64(count), .log = "Regenerating " + std::to_string(count) + " thumbnails…"});
    int regenerated = 0;
    // One preview at a time: they share a few slots with the cards someone is hovering right now.
    bool previewing = false;
    Signal previewDone;
    const int errors = eachWithProgress(
        job, count,
        [](std::size_t done, std::size_t total) { return "Regenerated " + std::to_string(done) + "/" + std::to_string(total) + " thumbnails…"; },
        [&](std::size_t i) { return "thumbnail regeneration failed for media " + std::to_string(ids[i]) + ":"; },
        [&](std::size_t i) {
          const auto row = findMedia(ids[i]);
          if (!row || !exists(row->path)) return;
          generateThumbnail(row->path, row->id, row->type, row->durationSeconds);
          if (row->isVideo() && thumbnailCacheEnabled()) {
            previewDone.wait([&] { return !previewing; });
            previewing = true;
            Finally next([&] {
              previewing = false;
              previewDone.notifyAll();
            });
            generateSprite(*row);
          }
          regenerated++;
        },
        fileWorkers());
    return "Completed. " + std::to_string(regenerated) + " regenerated" + (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
  }, libraryId, key);
}

}  // namespace

std::string thumbPathFor(i64 mediaId) { return joinPath(app().thumbsDir, std::to_string(mediaId) + ".webp"); }

std::string imageHash(const std::string& sourcePath, i64 mediaId) {
  Unlocked reading;
  try {
    return computeDHash(sourcePath);
  } catch (const std::exception&) {
    // A format libvips can't read (BMP) is hashed from its thumbnail.
    return computeDHash(thumbPathFor(mediaId));
  }
}

void generateThumbnail(const std::string& sourcePath, i64 mediaId, const std::string& type, std::optional<double> durationSeconds) {
  // A grid and a dashboard row asking for the same missing thumbnail share one run.
  static auto& runs = *new SharedRuns<bool>;
  runs.run(mediaId, [&] {
    const std::string dest = thumbPathFor(mediaId);
    // Renamed into place, so a request that comes in between gets the old file or the new one, never a mix.
    const std::string part = dest + "." + std::to_string(processId()) + ".part";
    {
      Unlocked work;
      try {
        if (type == "video") frameToWebp(sourcePath, part, durationSeconds && *durationSeconds > 1 ? *durationSeconds * 0.3 : 0);
        else imageThumbnail(sourcePath, part);
        renameFile(part, dest);
      } catch (...) {
        removeAll(part);
        throw;
      }
    }
    db().run("UPDATE media SET thumbnail_path = ?, thumb_at = ? WHERE id = ?", dest, nowMs(), mediaId);
    return true;
  });
}

void enqueueBulkThumbnailRegenerate() { regenerateJob("Regenerate all thumbnails", db().ids("SELECT id FROM media ORDER BY id")); }

Json enqueueThumbnailRegenerate(const std::vector<i64>& mediaIds, std::optional<i64> libraryId) {
  std::unordered_set<i64> live;
  for (const auto& part : chunked(mediaIds, ID_CHUNK))
    for (const i64 id : db().ids("SELECT id FROM media WHERE id IN (" + placeholders(part.size()) + ")", part)) live.insert(id);
  std::vector<i64> ids;
  for (const i64 id : mediaIds)
    if (live.contains(id)) ids.push_back(id);
  return regenerateJob("Regenerate " + std::to_string(ids.size()) + " thumbnail" + (ids.size() == 1 ? "" : "s"), ids, libraryId);
}

}  // namespace sakuya
