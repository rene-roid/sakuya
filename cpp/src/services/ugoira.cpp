#include <algorithm>

#include "app/config.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "core/zip.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

/**
 * Pixiv only gives the real delays while gallery-dl downloads, so frames already on disk are put together at
 * a fixed rate.
 */
constexpr double FRAME_SECONDS = 1.0 / 15;

/** gallery-dl's name for one: "<illust_id>_p<n>.zip". */
bool isUgoiraName(const std::string& name) {
  const auto parts = split(asciiLower(name), '_');
  return parts.size() == 2 && parseDigits(parts[0]) && startsWith(parts[1], "p") && endsWith(parts[1], ".zip") &&
         parseDigits(std::string_view(parts[1]).substr(1, parts[1].size() - 5));
}

/** A zero-padded number; nothing else, so no name in the zip can lead out of the folder it is unpacked to. */
bool isFrameName(const std::string& name) {
  const auto dot = name.find('.');
  const std::string ext = dot == std::string::npos ? "" : asciiLower(name.substr(dot));
  return (ext == ".jpg" || ext == ".jpeg" || ext == ".png") && parseDigits(name.substr(0, dot));
}

/** For ffmpeg's list format: in single quotes, with those inside escaped. */
std::string listEntry(const std::string& path) { return "file '" + replaceAll(path, "'", "'\\''") + "'"; }

}  // namespace

std::optional<std::string> tryConvertUgoiraZip(const std::string& zipPath) {
  if (!isUgoiraName(basename(zipPath))) return std::nullopt;
  const std::string gif = zipPath.substr(0, zipPath.size() - 4) + ".gif", part = gif + ".part";
  Unlocked files;
  if (exists(gif)) return std::nullopt;

  std::optional<ZipFile> zip;
  std::vector<ZipFile::Entry> frames;
  try {
    zip.emplace(zipPath);
  } catch (const std::exception&) {
    return std::nullopt;
  }
  for (const auto& entry : zip->entries())
    if (!entry.isDir) frames.push_back(entry);
  if (frames.size() < 2 || !std::all_of(frames.begin(), frames.end(), [](const auto& e) { return isFrameName(e.name); })) return std::nullopt;
  std::sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) { return a.name < b.name; });

  std::string dir;
  Finally cleanUp([&] {
    if (!dir.empty()) removeAll(dir);
  });
  try {
    dir = makeTempDir("ugoira");
    // A list and not a "%06d" pattern: repeated frames are left out of these zips, and ffmpeg stops at the
    // first gap in the numbers.
    std::string list;
    for (const auto& frame : frames) {
      const std::string path = joinPath(dir, frame.name);
      writeFile(path, zip->read(frame));
      list += listEntry(path) + "\nduration " + numberText(FRAME_SECONDS) + "\n";
    }
    list += listEntry(joinPath(dir, frames.back().name));
    const std::string listPath = joinPath(dir, "frames.txt");
    writeFile(listPath, list);

    // A frame that doesn't decode fails the conversion. Skipped over, it left a shorter gif, and the zip,
    // the only copy of the other frames, was deleted.
    std::vector<std::string> args = {"-v", "error", "-y", "-xerror", "-err_detect", "explode"};
    if (const auto threads = app().limits.ffmpegThreads) args.insert(args.end(), {"-threads", std::to_string(*threads)});
    args.insert(args.end(), {"-f", "concat", "-safe", "0"});
    // The list itself is a playlist, so that reader is let in here, and hands the same limits down to the frames.
    std::vector<std::string> limits = localOnly();
    limits[3] = "concat," + limits[3];
    args.insert(args.end(), limits.begin(), limits.end());
    args.insert(args.end(), {"-i", listPath, "-vf", "split[s0][s1];[s0]palettegen[p];[s1][p]paletteuse", "-f", "gif", part});
    // Not by the exit code alone: ffmpeg 6.1 ends with 0 after a frame it could not decode, even with -xerror.
    const RunResult result = runProgram(ffmpegPath(), args);
    if (result.code != 0 || !trim(result.err).empty()) throw std::runtime_error("ffmpeg: " + trim(result.err));
    if (!exists(part)) throw std::runtime_error("ffmpeg did not produce an output file");
    renameFile(part, gif);
    // The zip can come out empty of the disk's cache in a power cut; the gif has to be on it first.
    syncToDisk(gif);
    zip.reset();
    removeFile(zipPath);
    return gif;
  } catch (const std::exception& err) {
    logError("ugoira conversion failed for " + zipPath + ": " + err.what());
    removeAll(part);
    return std::nullopt;
  }
}

}  // namespace sakuya
