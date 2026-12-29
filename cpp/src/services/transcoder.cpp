#include <unordered_set>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "lib/sharedRuns.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

// By extension and codec, which is what decides it for nearly every file; the container itself isn't looked at.
const std::unordered_set<std::string> SAFE_CONTAINERS = {".mp4", ".webm", ".m4v"};
const std::unordered_set<std::string> SAFE_VIDEO_CODECS = {"h264", "vp8", "vp9", "av1"};
const std::unordered_set<std::string> SAFE_AUDIO_CODECS = {"aac", "mp3", "opus", "vorbis"};

bool needsTranscode(const std::string& path) {
  if (!SAFE_CONTAINERS.contains(lowerExt(path))) return true;
  const ProbeResult probe = probeVideo(path);
  return (!probe.videoCodec.empty() && !SAFE_VIDEO_CODECS.contains(probe.videoCodec)) ||
         (!probe.audioCodec.empty() && !SAFE_AUDIO_CODECS.contains(probe.audioCodec));
}

void transcodeVideo(const std::string& source, i64 mediaId) {
  const std::string dest = transcodePathFor(mediaId);
  // The process id keeps an encoder left over from a killed server from writing into this one's file.
  const std::string part = dest + "." + std::to_string(processId()) + ".part";
  std::vector<std::string> args = {"-y"};
  // Under a CPU budget this is the main thing to bound: the longest job there is, and the only one that
  // spreads over every core it sees.
  if (const auto threads = app().limits.ffmpegThreads) args.insert(args.end(), {"-threads", std::to_string(*threads)});
  args.insert(args.end(), localOnly().begin(), localOnly().end());
  args.insert(args.end(), {"-i", source,
                           // H.264 in 4:2:0 needs even sizes, and 8-bit 4:2:0 is the only form every browser plays.
                           "-vf", "scale=trunc(iw/2)*2:trunc(ih/2)*2", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-preset", "veryfast",
                           "-crf", "23", "-c:a", "aac", "-movflags", "+faststart"});
  // The same bound for the encoder: an option in front of -i is for reading only.
  if (const auto threads = app().limits.ffmpegThreads) args.insert(args.end(), {"-threads", std::to_string(*threads)});
  // ffmpeg picks the format from the extension and has none for ".part".
  args.insert(args.end(), {"-f", "mp4", part});
  Unlocked work;
  try {
    run(ffmpegPath(), args);
    renameFile(part, dest);
  } catch (...) {
    removeAll(part);
    throw;
  }
}

/** A transcode written after the source last changed. A scan that sees new content deletes it. */
bool hasCurrentTranscode(i64 mediaId, const std::string& source) {
  const auto made = statFile(transcodePathFor(mediaId)), from = statFile(source);
  return made && from && made->mtimeNs >= from->mtimeNs;
}

/** True when it was transcoded, false when there was nothing to do. */
bool processOne(i64 mediaId) {
  // The bulk "check all videos" job can overlap a library's own: a video both want is encoded once.
  static auto& runs = *new SharedRuns<bool>;
  // Also after a failure: every scan retried a broken video, hours into the encode in the worst case.
  // "Transcode all videos" still tries it again.
  const auto mark = [&] { db().run("UPDATE media SET transcoded_at = ? WHERE id = ?", nowMs(), mediaId); };
  bool needed = false;
  try {
    const auto row = findMedia(mediaId);
    if (row && row->isVideo()) {
      {
        Unlocked files;
        // The dates before the probe, so a library that is done costs a look per video, not an ffprobe.
        needed = exists(row->path) && !hasCurrentTranscode(row->id, row->path) && needsTranscode(row->path);
      }
      if (needed)
        runs.run(row->id, [&] {
          transcodeVideo(row->path, row->id);
          return true;
        });
    }
  } catch (...) {
    mark();
    throw;
  }
  mark();
  return needed;
}

}  // namespace

std::string transcodePathFor(i64 mediaId) { return joinPath(app().transcodesDir, std::to_string(mediaId) + ".mp4"); }

std::string playablePathFor(i64 mediaId, const std::string& sourcePath) {
  std::string transcoded = transcodePathFor(mediaId);
  return exists(transcoded) ? transcoded : sourcePath;
}

void clearStaleTranscodes() {
  if (!exists(app().transcodesDir)) return;
  for (const auto& entry : listDir(app().transcodesDir))
    if (endsWith(entry.name, ".part")) removeAll(joinPath(app().transcodesDir, entry.name));
}

Json enqueueTranscodeJob(const std::vector<i64>& mediaIds, const std::string& label) {
  return enqueueJob("transcode", label, [mediaIds](JobHandle& job) { return runTranscodeJob(job, mediaIds); }, std::nullopt, "transcode-all");
}

std::string runTranscodeJob(JobHandle& job, const std::vector<i64>& mediaIds) {
  job.update({.total = i64(mediaIds.size()), .log = "Checking " + std::to_string(mediaIds.size()) + " videos…"});
  int transcoded = 0, skipped = 0;
  const int errors = eachWithProgress(
      job, mediaIds.size(),
      [](std::size_t done, std::size_t total) { return "Processed " + std::to_string(done) + "/" + std::to_string(total) + "…"; },
      [&](std::size_t i) { return "transcode failed for media " + std::to_string(mediaIds[i]) + ":"; },
      [&](std::size_t i) { (processOne(mediaIds[i]) ? transcoded : skipped)++; });
  return "Completed. " + std::to_string(transcoded) + " transcoded, " + std::to_string(skipped) + " already playable" +
         (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
}

void enqueueBulkTranscodeCheck() {
  enqueueTranscodeJob(db().ids("SELECT id FROM media WHERE type = 'video' ORDER BY id"), "Check all videos for playback compatibility");
}

}  // namespace sakuya
