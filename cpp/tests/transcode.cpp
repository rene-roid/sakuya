#include <set>

#include "app/jobs.hpp"
#include "app/settings.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

namespace {
/** A one-second mkv, which browsers can't play, so it always needs a transcode. */
std::string mkv(const std::string& name) {
  const std::string path = at(name + ".mkv");
  ffmpeg({"-f", "lavfi", "-i", "testsrc=duration=1:size=64x64:rate=10", path});
  return path;
}
i64 mkvMedia(const std::string& name) {
  const std::string path = mkv(name);
  return addMedia(1, path, {.type = "video", .size = statFile(path)->size});
}
i64 enqueue(i64 id) {
  Locked lock;
  return enqueueTranscodeJob({id}, "transcode")["id"].get<i64>();
}
bool transcoded(i64 id) { return exists(at("transcodes/" + std::to_string(id) + ".mp4")); }
i64 madeAt(i64 id) { return statFile(at("transcodes/" + std::to_string(id) + ".mp4"))->mtimeNs; }

/** A library with two videos on disk. `index` adds the next one as a scan would, with the lock held. */
struct Videos {
  i64 library;
  std::vector<std::string> sources;
  std::vector<i64> ids;
  explicit Videos(const std::string& name) : library(addLibrary(name)), sources{mkv(name + "-first"), mkv(name + "-second")} {
    Locked lock;
    setSetting("video_transcode_enabled", "1");
  }
  void index() {
    const std::string& path = sources[ids.size()];
    ids.push_back(addMedia(library, path, {.type = "video"}));
  }
  Json done() {
    waitUntil([&] {
      return !db().getInt("SELECT 1 FROM jobs WHERE library_id = ? AND type = 'transcode' AND status IN ('queued', 'running') LIMIT 1", library);
    }, 30'000);
    Json out = Json::array();
    for (const i64 id : ids) out.push_back(transcoded(id));
    return out;
  }
};
}  // namespace

TEST("a video in a container browsers cannot play is transcoded to mp4") {
  const i64 id = mkvMedia("clip");
  CHECK(contains(waitForJob(enqueue(id))["log"].get<std::string>(), "1 transcoded"));
  CHECK_EQ(namesIn(at("transcodes")), Json::array({std::to_string(id) + ".mp4"}));
  const std::string codecs = run(ffprobePath(), {"-v", "error", "-show_entries", "stream=codec_name,pix_fmt", "-of", "csv=p=0", at("transcodes/" + std::to_string(id) + ".mp4")});
  CHECK(contains(codecs, "h264") && contains(codecs, "yuv420p"));
}

TEST("two jobs transcoding the same video at once share one encode") {
  // The bulk "check all videos" job has no key, so it can run beside a library's after-scan transcode.
  const i64 id = mkvMedia("shared");
  const i64 a = enqueue(id), b = enqueue(id);
  for (const i64 job : {a, b}) {
    const Json row = waitForJob(job);
    CHECK_EQ(row["status"], "done");
    CHECK(!contains(row["log"].get<std::string>(), "error"));
  }
  CHECK(transcoded(id));
}

TEST("a video whose transcode is newer than its source is not encoded again") {
  const i64 id = mkvMedia("kept");
  waitForJob(enqueue(id));
  const i64 before = madeAt(id);
  CHECK(contains(waitForJob(enqueue(id))["log"].get<std::string>(), "0 transcoded, 1 already playable"));
  CHECK_EQ(madeAt(id), before);
}

TEST("a video a later scan finds while a transcode of its library runs still gets transcoded") {
  Videos videos("running");
  std::set<i64> running;
  bool overlapped = false, rescanned = false;
  int listener;
  {
    Locked lock;
    listener = jobEvents().on([&](const Json& job) {
      if (job["type"] != "transcode" || job["libraryId"] != videos.library) return;
      if (job["status"] == "running") running.insert(job["id"].get<i64>());
      else running.erase(job["id"].get<i64>());
      if (running.size() > 1) overlapped = true;
      if (job["status"] == "running" && !rescanned) {
        rescanned = true;
        videos.index();
        dispatchAfterScan(videos.library);
      }
    });
    videos.index();
    dispatchAfterScan(videos.library);
  }
  CHECK_EQ(videos.done(), Json({true, true}));
  Locked lock;
  jobEvents().off(listener);
  CHECK(!overlapped);
}

TEST("a video a later scan finds while a transcode of its library waits in the queue still gets transcoded") {
  Videos videos("waiting");
  {
    Locked lock;
    for (int i = 0; i < 2; i++) {
      videos.index();
      dispatchAfterScan(videos.library);
    }
  }
  CHECK_EQ(videos.done(), Json({true, true}));
}

TEST("a video with an odd size is transcoded, and one that cannot be is not tried after every scan") {
  const std::string source = at("odd.mkv"), broken = at("broken.mkv");
  ffmpeg({"-f", "lavfi", "-i", "testsrc=duration=1:size=65x63:rate=10", "-pix_fmt", "yuv444p", source});
  writeFile(broken, "not a video");
  const i64 odd = addMedia(1, source, {.type = "video"}), bad = addMedia(1, broken, {.type = "video"});
  i64 job;
  {
    Locked lock;
    job = enqueueJob("transcode", "odd", [&](JobHandle& handle) { return runTranscodeJob(handle, {odd, bad}); })["id"].get<i64>();
  }
  waitForJob(job);
  CHECK(transcoded(odd) && !transcoded(bad));
  CHECK(!sqlOne("SELECT transcoded_at FROM media WHERE id = ?", bad).is_null());
  for (const auto& name : namesIn(at("transcodes"))) CHECK(endsWith(name, ".mp4"));
}
