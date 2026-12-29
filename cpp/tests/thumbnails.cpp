#include <thread>

#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

namespace {
Api& api() {
  static Api a({registerMediaRoutes});
  return a;
}
i64 picture() {
  static const i64 id = [] {
    writePng(at("a.png"), "#ff0000");
    return addMedia(addLibrary(), at("a.png"));
  }();
  return id;
}
std::string url(const std::string& rest = "") { return "/api/media/" + std::to_string(picture()) + rest; }
std::string cacheControl(const std::string& query = "") { return api().get(url("/thumbnail" + query)).header("cache-control"); }
i64 thumbAt() { return api().get(url()).json()["thumbAt"].get<i64>(); }
}  // namespace

TEST("a thumbnail is kept for good only under the version it has now") {
  cacheControl();  // the first request makes it
  const i64 made = thumbAt();
  CHECK(made > 0);
  const std::string version = "?v=" + std::to_string(made);
  CHECK_EQ(cacheControl(version), "private, max-age=31536000, immutable");
  CHECK_EQ(cacheControl(), "private, no-cache");
  sleepMs(2);
  api().send("POST", url("/thumbnail/regenerate"));
  CHECK(thumbAt() > made);
  CHECK_EQ(cacheControl(version), "private, no-cache");
}

TEST("many asking for one thumbnail at once make it once and leave no half file") {
  removeAll(at("thumbnails/" + std::to_string(picture()) + ".webp"));
  sqlRun("UPDATE media SET thumbnail_path = NULL WHERE id = ?", picture());
  std::vector<std::thread> threads;
  std::atomic<int> served = 0;
  for (int i = 0; i < 6; i++) threads.emplace_back([&] { served += api().get(url("/thumbnail")).status == 200; });
  for (auto& t : threads) t.join();
  CHECK_EQ(served.load(), 6);
  CHECK_EQ(namesIn(at("thumbnails")), Json::array({std::to_string(picture()) + ".webp"}));
}

TEST("a video's thumbnail is a frame of it, and a file that can't be read is an error that keeps the old one") {
  const std::string clip = at("clip.mp4");
  CHECK(makeVideo(clip, 2));
  const i64 id = addMedia(1, clip, {.type = "video"});
  Locked lock;
  generateThumbnail(clip, id, "video", 2.0);
  const std::string thumb = thumbPathFor(id);
  CHECK_EQ(imageInfo(thumb).width, imageInfo(thumb).height);
  CHECK_EQ(db().getText("SELECT thumbnail_path FROM media WHERE id = ?", id).value_or(""), thumb);
  const std::string before = readFile(thumb);
  writeFile(clip, "no video");
  bool failed = false;
  try {
    generateThumbnail(clip, id, "video", 2.0);
  } catch (const std::exception&) {
    failed = true;
  }
  CHECK(failed);
  CHECK(readFile(thumb) == before);
}
