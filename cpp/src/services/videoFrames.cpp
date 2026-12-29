#include <algorithm>
#include <cmath>
#include <format>

#include "app/config.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "lib/phash.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

/** Inside the data folder, so that a start can sweep what a crash left. */
std::string framesDir() { return joinPath(app().dataDir, "video-frames"); }

/** Intros and outros are often black or a title card. */
constexpr double EDGE_SECONDS = 1;
/** Closer than this, two frames are usually the same picture and only cost another inference. */
constexpr double MIN_SPACING_SECONDS = 0.5;
/** Hash distance up to which two frames have the same layout; the cut-off of "similar images". */
constexpr int SAME_LAYOUT_DISTANCE = 10;
/** The hash ignores colour, so a red and a blue frame of one layout also need mean colours this close. */
constexpr double SAME_COLOUR_DISTANCE = 24;

bool sameFrame(const FrameSignature& a, const FrameSignature& b) {
  if (hammingDistance(a.hash, b.hash) > SAME_LAYOUT_DISTANCE) return false;
  for (std::size_t i = 0; i < std::min(a.mean.size(), b.mean.size()); i++)
    if (std::abs(a.mean[i] - b.mean[i]) > SAME_COLOUR_DISTANCE) return false;
  return true;
}

}  // namespace

std::vector<double> frameTimes(std::optional<double> durationSeconds, int count) {
  const double duration = durationSeconds.value_or(0);
  if (!std::isfinite(duration) || duration <= 0 || count < 1) return {};
  const double margin = duration >= EDGE_SECONDS * 2 + MIN_SPACING_SECONDS * 2 ? EDGE_SECONDS : 0;
  const double window = duration - margin * 2;
  const int n = int(std::max(1.0, std::min(double(count), std::floor(window / MIN_SPACING_SECONDS))));
  std::vector<double> out;
  for (int i = 0; i < n; i++) out.push_back(std::floor((margin + window * (i + 0.5) / n) * 100 + 0.5) / 100);
  return out;
}

FrameSignature frameSignature(const std::string& imagePath) {
  Unlocked reading;
  std::vector<double> mean = Image::open(imagePath).means();
  mean.resize(3, mean.empty() ? 0 : mean[0]);
  return {computeDHash(imagePath), std::move(mean)};
}

std::vector<std::size_t> distinctFrames(const std::vector<FrameSignature>& signatures) {
  std::vector<std::size_t> kept;
  for (std::size_t i = 0; i < signatures.size(); i++)
    if (std::none_of(kept.begin(), kept.end(), [&](std::size_t k) { return sameFrame(signatures[k], signatures[i]); })) kept.push_back(i);
  return kept;
}

void clearStaleFrames() { removeAll(framesDir()); }

void withVideoFrames(const std::string& sourcePath, const std::vector<double>& times,
                     const std::function<void(const std::vector<std::string>& frames)>& use) {
  makeDirs(framesDir());
  const std::string dir = makeTempDir("f", framesDir());
  Finally cleanUp([&] { removeAll(dir); });
  std::vector<std::string> frames;
  for (std::size_t i = 0; i < times.size(); i++) {
    const std::string dest = joinPath(dir, std::to_string(i) + ".png");
    // One thread, one frame at a time: what a thumbnail job over the same folder would use.
    std::vector<std::string> args = {"-v", "error", "-threads", "1", "-ss", std::format("{:.2f}", times[i])};
    args.insert(args.end(), localOnly().begin(), localOnly().end());
    args.insert(args.end(), {"-i", sourcePath, "-frames:v", "1", "-vf", "scale=640:640:force_original_aspect_ratio=decrease", "-y", dest});
    try {
      run(ffmpegPath(), args);
    } catch (const std::exception&) {
      continue;
    }
    if (exists(dest)) frames.push_back(dest);
  }
  use(frames);
}

}  // namespace sakuya
