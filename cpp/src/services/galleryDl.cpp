#include <cmath>
#include <filesystem>
#include <format>

#include "app/config.hpp"
#include "app/jobs.hpp"
#include "app/settings.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "services/download.hpp"
#include "services/downloads.hpp"

namespace sakuya {
namespace {

std::string ownProgram() { return joinPath(app().downloaderBinDir, OS == Os::Windows ? "gallery-dl.exe" : "gallery-dl"); }

std::optional<std::string> versionOf(const std::string& program) {
  try {
    const std::string version = trim(run(program, {"--version"}));
    return version.empty() ? std::nullopt : std::optional(version);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

}  // namespace

GalleryDl detectGalleryDl() {
  if (const std::string known = getSetting("gallery_dl_path"); !known.empty() && exists(known))
    if (const auto version = versionOf(known)) return {known, version};
  for (const std::string& program : {ownProgram(), std::string("gallery-dl")}) {
    if (isAbsolute(program) && !exists(program)) continue;
    if (const auto version = versionOf(program)) {
      setSetting("gallery_dl_path", program);
      return {program, version};
    }
  }
  return {};
}

Json installGalleryDl() {
  return enqueueJob("downloader-install", "Install gallery-dl", [](JobHandle& job) {
    const std::string asset = OS == Os::Windows ? "gallery-dl.exe" : "gallery-dl.bin", program = ownProgram();
    job.update({.total = 100, .log = "Downloading " + asset + "…"});
    i64 last = 0;
    downloadFile("https://codeberg.org/mikf/gallery-dl/releases/download/latest/" + asset, program, [&](i64 received, i64 total) {
      const i64 percent = total ? std::llround(double(received) / double(total) * 100) : 0;
      if (percent == last) return;
      last = percent;
      Locked lock;
      job.update({.progress = percent, .log = std::format("Downloading: {:.1f} / {:.1f} MB", double(received) / 1e6, double(total) / 1e6)});
    });
    if (OS != Os::Windows) std::filesystem::permissions(P(program), std::filesystem::perms(0755));
    const auto version = versionOf(program);
    if (!version) throw std::runtime_error("Downloaded binary failed to run (--version check failed)");
    setSetting("gallery_dl_path", program);
    return "Installed gallery-dl " + *version + ".";
  });
}

}  // namespace sakuya
