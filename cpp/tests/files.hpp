#pragma once
// Helpers for tests of what works on files: pictures and videos on disk, scans, zips.
#include <httplib.h>

#include <algorithm>
#include <atomic>

#include "core/process.hpp"
#include "helpers.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"

namespace sakuya::test {

/** main() sets it for the bundled ffmpeg, which crashes on some recordings without. */
#define FFMPEG_SUITE static const Setup ffmpegSetup(__FILE__, [](Json&) { setEnv("GCONV_PATH", "/nonexistent"); });

inline std::string at(const std::string& name) { return joinPath(dataDir(), name); }

inline void writePng(const std::string& path, const std::string& colour, int width = 8, int height = 8) {
  makeDirs(dirname(path));
  writeFile(path, pngOf(width, height, colour));
}

/** Names in a folder, sorted; none for one that isn't there. */
inline std::vector<std::string> namesIn(const std::string& dir) {
  std::vector<std::string> out;
  if (exists(dir))
    for (const auto& entry : listDir(dir)) out.push_back(entry.name);
  std::sort(out.begin(), out.end());
  return out;
}

inline i64 attach(i64 library, const std::string& dir) {
  makeDirs(dir);
  return sqlRun("INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, ?)", library, dir, nowMs());
}

/** The finished job. */
inline Json scan(i64 library) {
  i64 id;
  {
    Locked lock;
    id = enqueueScanJob(library)["id"].get<i64>();
  }
  return waitForJob(id);
}

/** Every row of a library, by file name. */
inline Json rowsIn(i64 library) { return sqlAll("SELECT * FROM media WHERE library_id = ? ORDER BY filename", library); }

/** ffmpeg with these arguments; fails the test when it does. */
inline void ffmpeg(std::vector<std::string> args) {
  args.insert(args.begin(), {"-v", "error", "-y"});
  run(ffmpegPath(), args);
}

inline bool isRoot() {
#ifdef _WIN32
  return true;  // no such permissions to test with
#else
  return geteuid() == 0;
#endif
}
/** Takes or gives permissions of a folder for a scope. */
class Mode {
 public:
  Mode(std::string path, unsigned mode) : path_(std::move(path)) { set(mode); }
  ~Mode() { set(0755); }

 private:
  void set(unsigned mode) { std::filesystem::permissions(P(path_), std::filesystem::perms(mode)); }
  std::string path_;
};

/** A zip with the files as they are, uncompressed. */
inline std::string zipOf(const std::vector<std::pair<std::string, std::string>>& files) {
  const auto crc = [](const std::string& data) {
    std::uint32_t c = ~0u;
    for (const unsigned char byte : data) {
      c ^= byte;
      for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
  };
  const auto le = [](std::uint32_t value, int bytes) {
    std::string out;
    for (int i = 0; i < bytes; i++) out += char(value >> 8 * i);
    return out;
  };
  std::string body, directory;
  for (const auto& [name, data] : files) {
    const auto size = std::uint32_t(data.size());
    const std::string common = le(20, 2) + le(0, 8) + le(crc(data), 4) + le(size, 4) + le(size, 4) + le(std::uint32_t(name.size()), 2) + le(0, 2);
    directory += le(0x02014b50, 4) + le(20, 2) + common + le(0, 10) + le(std::uint32_t(body.size()), 4) + name;
    body += le(0x04034b50, 4) + common + name + data;
  }
  const auto count = std::uint32_t(files.size());
  return body + directory + le(0x06054b50, 4) + le(0, 4) + le(count, 2) + le(count, 2) + le(std::uint32_t(directory.size()), 4) +
         le(std::uint32_t(body.size()), 4) + le(0, 2);
}

/** Pictures of four colours, as pixiv packs an animation. `spoiled` replaces the third. */
inline std::string ugoiraZip(const std::string& spoiled = "") {
  std::vector<std::pair<std::string, std::string>> frames;
  for (int i = 0; i < 4; i++)
    frames.emplace_back("00000" + std::to_string(i) + ".png", i == 2 && !spoiled.empty() ? spoiled : pngOf(64, 48, "#" + std::to_string(i) + "0" + std::to_string(i) + "080"));
  return zipOf(frames);
}

}  // namespace sakuya::test
