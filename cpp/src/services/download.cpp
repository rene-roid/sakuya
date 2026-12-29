#include "services/download.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>

#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"

namespace sakuya {
namespace {

/** Separates the headers curl writes in front of the body. A redirect or a "100 Continue" has a set of its own. */
class HeaderReader {
 public:
  /** What of `piece` is body; nothing while the headers of the final answer are still coming. */
  std::string_view feed(std::string_view piece) {
    if (done_) return piece;
    text_ += piece;
    for (std::size_t end; (end = text_.find("\r\n\r\n")) != std::string::npos;) {
      const std::string block = text_.substr(0, end);
      text_.erase(0, end + 4);
      read(block);
      if (status >= 200 && !redirects_) {
        done_ = true;
        return text_;
      }
    }
    if (text_.size() > 1 << 20) throw std::runtime_error("the server's answer makes no sense");
    return {};
  }
  bool done() const { return done_; }

  /** Of the last answer; 0 before any. */
  int status = 0;
  i64 total = 0;

 private:
  void read(const std::string& block) {
    const auto lines = split(block, '\n');
    const auto words = split(lines[0], ' ');  // "HTTP/1.1 200 OK"
    status = words.size() > 1 ? int(parseDigits(trim(words[1])).value_or(0)) : 0;
    total = 0;
    bool location = false;
    for (const auto& line : lines) {
      const auto colon = line.find(':');
      if (colon == std::string::npos) continue;
      const std::string name = asciiLower(line.substr(0, colon));
      if (name == "content-length") total = parseDigits(trim(line.substr(colon + 1))).value_or(0);
      if (name == "location") location = true;
    }
    redirects_ = location && status >= 300 && status < 400;
  }
  std::string text_;
  bool redirects_ = false, done_ = false;
};

}  // namespace

void downloadFile(const std::string& url, const std::string& dest, const std::function<void(i64, i64)>& onProgress) {
  Unlocked others;
  const std::string scheme = asciiLower(url.substr(0, 8));
  if (!startsWith(scheme, "https://") && !startsWith(scheme, "http://")) throw std::runtime_error("Not a web address: " + url);
  if (!findProgram("curl")) throw std::runtime_error("Downloading needs the program curl, which was not found");

  const std::string part = dest + ".part";
  std::ofstream file;
  Finally cleanUp([&] {
    if (!file.is_open()) return;
    file.close();
    removeAll(part);
  });
  HeaderReader headers;
  i64 received = 0;
  const auto refused = [&] { return std::runtime_error("Download failed (" + std::to_string(headers.status) + ") for " + url); };
  const auto take = [&](const std::string& piece) {
    const std::string_view body = headers.feed(piece);
    if (!headers.done()) return;
    if (headers.status >= 300) throw refused();
    if (!file.is_open()) file.open(P(part), std::ios::binary | std::ios::trunc);
    if (!file.write(body.data(), std::streamsize(body.size()))) throw std::runtime_error("Could not write " + part);
    received += i64(body.size());
    if (!body.empty()) onProgress(received, headers.total);
  };
  // The headers and the body come through one pipe, so a full disk is noticed here and ends curl.
  const RunResult result = runProgram("curl",
                                      {"--disable",  // no ~/.curlrc: it could add output of its own
                                       "--silent", "--show-error", "--include", "--suppress-connect-headers", "--location", "--max-redirs", "20",
                                       "--proto", "=http,https", "--proto-redir", "=http,https", "--globoff", "--connect-timeout", "30",
                                       // Nothing at all for five minutes: the connection is dead.
                                       "--speed-limit", "1", "--speed-time", "300", "--url", url},
                                      {}, take);
  if (result.code) throw std::runtime_error("Download failed for " + url + ": " + trim(result.err));
  if (!headers.done()) throw refused();
  if (headers.total && received != headers.total)
    throw std::runtime_error("Download failed for " + url + ": got " + std::to_string(received) + " of " + std::to_string(headers.total) + " bytes");
  file.close();
  if (file.fail()) {
    removeAll(part);
    throw std::runtime_error("Could not write " + part);
  }
  renameFile(part, dest);
}

bool haveFiles(const std::vector<ModelFile>& files, const std::string& dir) {
  return std::all_of(files.begin(), files.end(), [&](const ModelFile& f) { return exists(joinPath(dir, f.file)); });
}
i64 sizeOfFiles(const std::vector<ModelFile>& files, const std::string& dir) {
  i64 sum = 0;
  for (const auto& f : files)
    if (const auto stat = statFile(joinPath(dir, f.file))) sum += stat->size;
  return sum;
}

std::string megabytes(i64 bytes) { return std::to_string(std::llround(double(bytes) / 1e6)); }

void downloadMissing(JobHandle& job, const std::vector<ModelFile>& files, const std::string& dir, const std::string& log) {
  i64 total = 0, before = 0;
  for (const auto& f : files) total += f.approxBytes;
  job.update({.progress = 0, .total = 100, .log = log});
  for (const auto& f : files) {
    const std::string dest = joinPath(dir, f.file);
    i64 lastPct = -1;
    if (!exists(dest))
      downloadFile(f.url, dest, [&](i64 received, i64) {
        const i64 pct = std::min<i64>(99, std::llround(double(before + received) / double(total) * 100));
        if (pct == lastPct) return;
        lastPct = pct;
        Locked lock;
        job.update({.progress = pct, .log = std::string("Downloading ") + f.file + ": " + megabytes(received) + " MB"});
      });
    before += f.approxBytes;
  }
}

}  // namespace sakuya
