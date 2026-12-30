#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
constexpr i64 NOW = 1'800'000'000'000, DAY = 86'400'000;
constexpr i64 OLD = NOW - 30 * DAY;    // outside the 14 days that are kept
constexpr i64 RECENT = NOW - 1 * DAY;  // inside them
constexpr i64 ORPHAN = 987'654;

std::string thumb(const std::string& name) { return joinPath(app().thumbsDir, name); }
std::string transcode(const std::string& name) { return joinPath(app().transcodesDir, name); }
void part(const std::string& path, i64 changed) {
  writeFile(path, "x");
  setMtime(path, changed);
}
i64 job(const char* status, i64 at) {
  return sqlRun("INSERT INTO jobs (type, label, status, created_at, updated_at) VALUES ('scan', 'j', ?, ?, ?)", status, at, at);
}
bool jobExists(i64 id) { return !sqlOne("SELECT 1 FROM jobs WHERE id = ?", id).is_null(); }
Json logs(i64 item) { return sqlOne("SELECT COUNT(*) FROM download_logs WHERE item_id = ?", item); }

/** Everything there is to clean, cleaned once. */
struct Cleaned {
  i64 live, tag, oldDone, oldError, recentDone, oldRunning, oldQueued, finishedLongAgo, finishedRecently, stillRunning;
  std::string id;
  Json result;
  Cleaned() {
    const i64 library = addLibrary("cleanup");
    live = addMedia(library, "/nowhere/live.png");
    id = std::to_string(live);
    writeFile(thumb(id + ".webp"), "x");
    writeFile(thumb(std::to_string(ORPHAN) + ".webp"), "x");
    writeFile(thumb("notes.txt"), "x");  // not ours to touch
    // Left by a process that died two days ago, and still being written.
    part(thumb(id + ".webp.4242.part"), NOW - 2 * DAY);
    part(thumb(std::to_string(ORPHAN) + ".webp.4242.part"), NOW - 60'000);
    part(transcode(id + ".mp4.part"), NOW - 2 * DAY);
    part(transcode(std::to_string(ORPHAN) + ".mp4.part"), NOW - 60'000);
    // Wrong on purpose, so there is something to correct.
    tag = sqlRun("INSERT INTO tags (name, category, usage_count) VALUES ('cleanup_tag', 'user', 99)");
    sqlRun("INSERT INTO media_tags (media_id, tag_id, source) VALUES (?, ?, 'user')", live, tag);
    oldDone = job("done", OLD);
    oldError = job("error", OLD);
    recentDone = job("done", RECENT);
    oldRunning = job("running", OLD);
    oldQueued = job("queued", OLD);
    const i64 batch = sqlRun("INSERT INTO download_batches (library_id, folder_path, created_at) VALUES (?, '/nowhere', ?)", library, OLD);
    const auto item = [&](const char* status, i64 updated, int lines) {
      const i64 itemId = sqlRun("INSERT INTO download_items (batch_id, url, status, created_at, updated_at) VALUES (?, 'http://x', ?, ?, ?)", batch, status, OLD, updated);
      for (int i = 0; i < lines; i++) sqlRun("INSERT INTO download_logs (item_id, line, created_at) VALUES (?, 'log', ?)", itemId, OLD);
      return itemId;
    };
    finishedLongAgo = item("done", OLD, 2);
    finishedRecently = item("done", RECENT, 1);
    stillRunning = item("running", OLD, 1);
    Locked lock;
    result = performCleanup(NOW);
  }
};
const Cleaned& cleaned() {
  static const Cleaned c;
  return c;
}
}  // namespace

TEST("orphan thumbnails go, live ones and unrelated files stay") {
  const auto& c = cleaned();
  CHECK_EQ(c.result["removedThumbs"], 2);  // the orphan and the stale partial
  CHECK(!exists(thumb(std::to_string(ORPHAN) + ".webp")));
  CHECK(exists(thumb(c.id + ".webp")) && exists(thumb("notes.txt")));
}

TEST("partial files a dead process left behind go, ones still being written stay") {
  const auto& c = cleaned();
  CHECK(!exists(thumb(c.id + ".webp.4242.part")) && !exists(transcode(c.id + ".mp4.part")));
  CHECK_EQ(c.result["removedTranscodes"], 1);
  CHECK(exists(thumb(std::to_string(ORPHAN) + ".webp.4242.part")) && exists(transcode(std::to_string(ORPHAN) + ".mp4.part")));
}

TEST("tag usage counts are counted again") {
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE id = ?", cleaned().tag), 1);
  CHECK(cleaned().result["resetTagCounts"] > 0);
}

TEST("only finished jobs past the time they are kept go") {
  const auto& c = cleaned();
  CHECK(!jobExists(c.oldDone) && !jobExists(c.oldError));
  CHECK_EQ(c.result["prunedJobs"], 2);
  // Recent history and anything not finished stays, however old.
  CHECK(jobExists(c.recentDone) && jobExists(c.oldRunning) && jobExists(c.oldQueued));
}

TEST("download logs go by when their item finished") {
  const auto& c = cleaned();
  CHECK_EQ(c.result["prunedDownloadLogs"], 2);
  CHECK_EQ(Json({logs(c.finishedLongAgo), logs(c.finishedRecently), logs(c.stillRunning)}), Json({0, 1, 1}));
}
