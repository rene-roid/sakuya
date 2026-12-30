#include "feed.hpp"

#include <array>
#include <cstdio>
#include <fstream>
#include <thread>

#include "core/crypto.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "platform.hpp"

namespace sakuya::desktop {
namespace {

constexpr const char* RELEASES = "https://github.com/rene-roid/sakuya/releases";

std::optional<std::array<i64, 3>> parseVersion(const std::string& text) {
  const auto parts = split(text, '.');
  if (parts.size() != 3) return std::nullopt;
  std::array<i64, 3> out{};
  for (int i = 0; i < 3; i++) {
    const auto n = parseDigits(parts[i]);
    if (!n) return std::nullopt;
    out[i] = *n;
  }
  return out;
}

/** Fails on any answer but success, follows redirects, and gives up on a connection that stalls. */
std::vector<std::string> curlArgs(const std::string& url) {
  std::vector<std::string> args = {"--fail", "--location", "--silent", "--show-error", "--connect-timeout", "20", "--speed-time", "60", "--speed-limit", "1"};
  // A feed of one's own can be a plain local server; a release never goes over anything but TLS.
  if (startsWith(url, "https:")) args.insert(args.end(), {"--proto", "=https", "--proto-redir", "=https"});
  args.push_back(url);
  return args;
}

std::string sha512Base64(const std::string& path) {
  std::ifstream file(P(path), std::ios::binary);
  Sha512 hash;
  std::string buffer(1 << 20, '\0');
  while (file.read(buffer.data(), std::streamsize(buffer.size())) || file.gcount())
    hash.update(std::string_view(buffer.data(), std::size_t(file.gcount())));
  std::string out = replaceAll(replaceAll(base64UrlEncode(hash.digest()), "-", "+"), "_", "/");
  while (out.size() % 4) out += '=';
  return out;
}

}  // namespace

bool isNewer(const std::string& version, const std::string& than) {
  const auto a = parseVersion(version), b = parseVersion(than);
  return a && b && *a > *b;
}

Release parseFeed(const std::string& text) {
  Release release;
  for (const auto& raw : split(text, '\n')) {
    const std::string line = trim(raw);
    auto value = [&](std::string_view key) -> std::optional<std::string> {
      if (!startsWith(line, key)) return std::nullopt;
      std::string v = trim(line.substr(key.size()));
      if (v.size() > 1 && (v.front() == '\'' || v.front() == '"') && v.back() == v.front()) v = v.substr(1, v.size() - 2);
      return v;
    };
    const bool top = !raw.empty() && raw[0] != ' ' && raw[0] != '-';
    if (const auto v = value("version:"); v && top) release.version = *v;
    else if (const auto v = value("path:"); v && top) release.file = *v;
    else if (const auto v = value("sha512:"); v && top) release.sha512 = *v;
    else if (const auto v = value("size:"); v && !release.size) release.size = parseDigits(*v).value_or(0);
  }
  if (!parseVersion(release.version) || release.file.empty() || release.sha512.empty()) throw std::runtime_error("The update feed can't be read");
  // It is joined to a folder of ours and later run.
  if (release.file.find_first_of("/\\:") != std::string::npos || release.file[0] == '.') throw std::runtime_error("The update feed names an unsafe file");
  return release;
}

Release ReleaseFeed::fetchRelease() {
  const std::string url = (o_.url.empty() ? std::string(RELEASES) + "/latest/download" : o_.url) + "/" + feedFile();
  const auto result = runProgram("curl", curlArgs(url));
  if (result.code) throw std::runtime_error(result.err.empty() ? "curl exited with " + std::to_string(result.code) : trim(result.err));
  return parseFeed(result.out);
}

std::string ReleaseFeed::download(const Release& release) {
  removeAll(o_.downloadDir);
  makeDirs(o_.downloadDir);
  const std::string file = joinPath(o_.downloadDir, release.file), part = file + ".part";
  const std::string base = o_.url.empty() ? std::string(RELEASES) + "/download/v" + release.version : o_.url;
  auto args = curlArgs(base + "/" + release.file);
  args.insert(args.end(), {"--output", part});
  auto curl = Child::spawn("curl", args, {.mergeStderr = true});
  std::string said;
  std::thread reader([&] {
    for (std::string piece; !(piece = curl->readOut()).empty();) said += piece;
  });
  i64 shown = -1;
  while (curl->running()) {
    sleepMs(200);
    const auto stat = statFile(part);
    const i64 percent = stat && release.size ? std::min<i64>(100, stat->size * 100 / release.size) : 0;
    if (percent != shown) o_.post([this, percent] { on.progress(double(percent)); });
    shown = percent;
  }
  reader.join();
  if (const int code = curl->wait()) throw std::runtime_error(said.empty() ? "curl exited with " + std::to_string(code) : trim(said));
  if (sha512Base64(part) != release.sha512) {
    removeAll(part);
    throw std::runtime_error("The downloaded update is damaged (sha512 checksum mismatch)");
  }
  renameFile(part, file);
  return file;
}

void ReleaseFeed::check() {
  on.checking();
  std::thread([this] {
    try {
      const Release release = fetchRelease();
      if (!isNewer(release.version, o_.currentVersion)) return o_.post([this] { on.notAvailable(); });
      o_.post([this, release] { on.available(release.version); });
      o_.log("[updates] downloading " + release.file);
      const std::string file = download(release);
      o_.post([this, release, file] {
        ready_ = file;
        on.downloaded(release.version);
      });
    } catch (const std::exception& err) {
      o_.post([this, message = std::string(err.what())] { on.failed(message); });
    }
  }).detach();
}

void ReleaseFeed::quitAndInstall() {
  installUpdate(ready_, true);
  ready_.clear();
  o_.quit();
}

void ReleaseFeed::quitting() {
  if (ready_.empty() || !installOnQuit) return;
  try {
    installUpdate(ready_, false);
  } catch (const std::exception& err) {
    o_.log(std::string("[updates] install on quit failed: ") + err.what());
  }
}

}  // namespace sakuya::desktop
