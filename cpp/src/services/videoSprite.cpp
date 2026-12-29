#include <format>

#include "app/config.hpp"
#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "lib/sharedRuns.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

/**
 * Each frame's short side, so a frame cropped to fill a square card still has 240 rows. The long side of very
 * wide or tall videos stops at 640: the whole strip must stay under webp's 16383 px.
 */
constexpr const char* SCALE = "scale=w='trunc(iw*min(240/min(iw\\,ih)\\,640/max(iw\\,ih))/2)*2':h=-2,setsar=1";
/**
 * Above this spacing every frame lands between keyframes of its own, so going to the nearest one is close
 * enough, and saves decoding from there to the exact spot.
 */
constexpr double KEYFRAME_ONLY_INTERVAL_S = 30;
/** Up to this length one pass over the whole video beats ten seeks. */
constexpr double SINGLE_PASS_MAX_S = 60;
/** Hovering asks for one card at a time; this keeps a sweep across a grid from starting an encoder for each. */
constexpr int MAX_PARALLEL = 2;

/** The one PNG ffmpeg writes to its output, or "" when it wrote nothing. */
std::string ffmpegPng(const std::vector<std::string>& before, const std::string& source, const std::vector<std::string>& after) {
  std::vector<std::string> args = {"-v", "error", "-threads", "1"};
  args.insert(args.end(), before.begin(), before.end());
  args.insert(args.end(), localOnly().begin(), localOnly().end());
  args.insert(args.end(), {"-i", source, "-an"});
  args.insert(args.end(), after.begin(), after.end());
  args.insert(args.end(), {"-frames:v", "1", "-f", "image2pipe", "-c:v", "png", "pipe:1"});
  return run(ffmpegPath(), args);
}

/** The whole strip from one pass, taking the first frame at or after each slot. */
Image singlePassStrip(const std::string& source, double interval) {
  const std::string slot = std::format("(selected_n+0.5)*{:.3f}", interval);
  // Frames nothing else refers to can be left out without harm to the rest, which halves the decoding.
  const std::string png = ffmpegPng({"-skip_frame", "noref"}, source,
                                    {"-vf", "select='gte(t-start_t\\," + slot + ")'," + SCALE + ",tile=" + std::to_string(SPRITE_FRAMES) + "x1"});
  if (png.empty()) throw std::runtime_error("ffmpeg produced no frames");
  return Image::fromBytes(png);
}

Image seekStrip(const std::string& source, double duration) {
  const bool keyframeOnly = duration / SPRITE_FRAMES >= KEYFRAME_ONLY_INTERVAL_S;
  std::vector<Image> frames;
  ImageOptions same;
  same.fit = Fit::Cover;
  for (const double t : spriteFrameTimes(duration)) {
    std::vector<std::string> before = {"-skip_frame", keyframeOnly ? "nokey" : "noref"};
    if (keyframeOnly) before.push_back("-noaccurate_seek");
    before.insert(before.end(), {"-ss", std::format("{:.3f}", t)});
    const std::string png = ffmpegPng(before, source, {"-vf", SCALE});
    // A slot past the last frame that decodes repeats the one before it rather than leaving a hole.
    if (png.empty()) {
      if (!frames.empty()) frames.push_back(frames.back());
      continue;
    }
    frames.push_back(Image::fromBytes(png, same));
    // All the size of the first.
    same.width = frames[0].width();
    same.height = frames[0].height();
  }
  if (frames.size() < std::size_t(SPRITE_FRAMES)) throw std::runtime_error("ffmpeg produced no frames");
  return Image::joinAcross(frames);
}

void writeSprite(const std::string& source, double duration, const std::string& dest) {
  (duration <= SINGLE_PASS_MAX_S ? singlePassStrip(source, duration / SPRITE_FRAMES) : seekStrip(source, duration)).saveWebp(dest, 70);
}

bool makeSprite(const MediaRow& row) {
  static int active = 0;
  static Signal& slotFree = *new Signal;
  slotFree.wait([] { return active < MAX_PARALLEL; });
  active++;
  Finally release([] {
    active--;
    slotFree.notifyAll();
  });

  const std::string dest = spritePathFor(row.id);
  const std::string part = dest + "." + std::to_string(processId()) + ".part";
  bool made = false;
  try {
    if (!row.isVideo() || row.durationSeconds.value_or(0) <= 0) throw std::runtime_error("not a video with a known duration");
    Unlocked work;
    writeSprite(row.path, *row.durationSeconds, part);
    renameFile(part, dest);
    made = true;
  } catch (const std::exception& err) {
    removeAll(part);
    logError("sprite generation failed for media " + std::to_string(row.id) + ": " + err.what());
  }
  // 0 frames stops the after-scan job from trying again.
  db().run("UPDATE media SET sprite_frames = ?, sprite_at = ? WHERE id = ?", made ? SPRITE_FRAMES : 0, nowMs(), row.id);
  return made;
}

}  // namespace

std::string spritePathFor(i64 mediaId) { return joinPath(app().thumbsDir, std::to_string(mediaId) + ".sprite.webp"); }

std::vector<double> spriteFrameTimes(double durationSeconds, int frames) {
  std::vector<double> out;
  for (int i = 0; i < frames; i++) out.push_back(durationSeconds * (i + 0.5) / frames);
  return out;
}

/** A sprite written after the source last changed. */
bool hasCurrentSprite(i64 mediaId, const std::string& sourcePath) {
  const auto made = statFile(spritePathFor(mediaId)), from = statFile(sourcePath);
  return made && from && made->mtimeNs >= from->mtimeNs;
}

void removeSprite(i64 mediaId) { removeAll(spritePathFor(mediaId)); }

bool generateSprite(const MediaRow& row) {
  static auto& runs = *new SharedRuns<bool>;
  return runs.run(row.id, [&] { return makeSprite(row); });
}

std::string runSpriteJob(JobHandle& job, const std::vector<i64>& mediaIds) {
  job.update({.total = i64(mediaIds.size()), .log = "Making previews for " + std::to_string(mediaIds.size()) + " videos…"});
  int made = 0, failed = 0;
  eachWithProgress(
      job, mediaIds.size(),
      [](std::size_t done, std::size_t total) { return "Made " + std::to_string(done) + "/" + std::to_string(total) + " video previews…"; },
      [&](std::size_t i) { return "sprite generation failed for media " + std::to_string(mediaIds[i]) + ":"; },
      [&](std::size_t i) {
        const auto row = findMedia(mediaIds[i]);
        if (row && row->isVideo() && exists(row->path)) (generateSprite(*row) ? made : failed)++;
      });
  return "Completed. " + std::to_string(made) + " video previews made" + (failed ? ", " + std::to_string(failed) + " videos without frames" : "") + ".";
}

void enqueueSpriteCatchUp(i64 libraryId) {
  if (!thumbnailCacheEnabled()) return;
  // Read again when the job starts, so one still waiting covers what later scans add.
  const auto pending = [libraryId] { return mediaIdsWhere("type = 'video' AND sprite_frames IS NULL", libraryId); };
  if (pending().empty()) return;
  const std::string name = db().getText("SELECT name FROM libraries WHERE id = ?", libraryId).value_or("Library");
  enqueueJob("thumbnail", "Video previews: " + name, [pending](JobHandle& job) { return runSpriteJob(job, pending()); }, libraryId,
             "sprite:" + std::to_string(libraryId));
}

}  // namespace sakuya
