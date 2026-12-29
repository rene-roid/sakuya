#include <set>

#include "core/crypto.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

namespace {
Api& api() {
  static Api a({registerMediaRoutes, registerSystemRoutes, registerTrashRoutes});
  return a;
}
std::string root() { return at("library"); }

/** testsrc draws a moving pattern and a frame counter, so every sampled frame differs. */
void writeVideo(const std::string& name, const std::string& size, int seconds, int rate = 10) {
  const std::string tmp = at("tmp-" + name);
  // A keyframe every two seconds, like most real files, so that seeking to keyframes lands near its slot.
  ffmpeg({"-f", "lavfi", "-i", "testsrc=duration=" + std::to_string(seconds) + ":size=" + size + ":rate=" + std::to_string(rate), "-g",
          std::to_string(rate * 2), "-pix_fmt", "yuv420p", "-f", "mp4", tmp});
  makeDirs(root());
  renameFile(tmp, joinPath(root(), name));
}
void rescan(i64 library) {
  CHECK_EQ(scan(library)["status"], "done");
  waitUntil([] { return !db().getInt("SELECT 1 FROM jobs WHERE type = 'thumbnail' AND status IN ('queued', 'running') LIMIT 1"); }, 60'000);
}
i64 library() {
  static const i64 id = [] {
    writeVideo("wide.mp4", "480x270", 4);
    writeVideo("tall.mp4", "180x320", 3);
    writePng(joinPath(root(), "still.png"), "#ff0000", 32, 32);
    const i64 lib = addLibrary("Sprites");
    attach(lib, root());
    rescan(lib);
    return lib;
  }();
  return id;
}
Json item(const std::string& name) {
  library();
  const Json list = api().get("/api/media").json();
  for (const auto& media : list["items"])
    if (media["filename"] == name) return media;
  fail(__FILE__, __LINE__, "no " + name);
}
std::string url(const Json& media, const std::string& rest = "") { return "/api/media/" + media["id"].dump() + rest; }
std::string spriteOf(const Json& media) { return at("thumbnails/" + media["id"].dump() + ".sprite.webp"); }
/** Without its version. */
Json shape(const Json& media) { return media.contains("sprite") ? Json({media["sprite"]["frames"], media["sprite"]["intervalSeconds"]}) : Json(); }
/** Width, height and how many of its ten frames are distinct. */
Json inspect(const std::string& webp) {
  const Pixels all = Image::fromBytes(webp).pixels();
  std::set<std::string> frames;
  const int width = all.width / 10;
  for (int i = 0; i < 10; i++) {
    std::string frame;
    for (int y = 0; y < all.height; y++) {
      const auto row = all.data.begin() + std::ptrdiff_t(y * all.width + i * width) * all.channels;
      frame.append(row, row + std::ptrdiff_t(width) * all.channels);
    }
    frames.insert(sha1Hex(frame));
  }
  return {all.width, all.height, frames.size()};
}
}  // namespace

TEST("the after-scan job gives every video a ten-frame sprite and lists its metadata") {
  const Json wide = item("wide.mp4");
  CHECK_EQ(shape(wide), Json({10, 0.4}));
  CHECK_EQ(shape(item("tall.mp4")), Json({10, 0.3}));
  CHECK_EQ(shape(item("still.png")), nullptr);

  const Reply res = api().get(url(wide, "/sprite?v=" + wide["sprite"]["version"].dump()));
  CHECK_EQ(res.status, 200);
  CHECK_EQ(res.header("content-type"), "image/webp");
  CHECK_EQ(res.header("x-sprite-frames"), "10");
  CHECK_EQ(res.header("x-sprite-interval"), "0.400");
  CHECK_EQ(res.header("cache-control"), "private, max-age=31536000, immutable");
  // 480x270 scaled so its short side is 240: 426x240 per frame, ten side by side.
  CHECK_EQ(inspect(res.body), Json({4260, 240, 10}));
}

TEST("a portrait video keeps its orientation in the sprite") {
  const Reply res = api().get(url(item("tall.mp4"), "/sprite"));
  CHECK_EQ(res.header("cache-control"), "private, max-age=3600");
  CHECK_EQ(inspect(res.body), Json({2400, 426, 10}));
}

TEST("an image has no sprite") {
  const Json still = item("still.png");
  CHECK_EQ(api().get(url(still, "/sprite")).status, 404);
  CHECK(!exists(spriteOf(still)));
}

TEST("a missing sprite is made on demand when a card asks for it") {
  const Json tall = item("tall.mp4");
  removeFile(spriteOf(tall));
  sqlRun("UPDATE media SET sprite_frames = NULL, sprite_at = NULL WHERE id = ?", tall["id"].get<i64>());
  CHECK_EQ(shape(item("tall.mp4")), nullptr);
  CHECK_EQ(api().get(url(tall, "/sprite")).status, 200);
  CHECK(exists(spriteOf(tall)));
  CHECK_EQ(shape(item("tall.mp4")), Json({10, 0.3}));
}

TEST("with the thumbnail cache off the sprite is not served") {
  const std::string sprite = url(item("wide.mp4"), "/sprite");
  api().send("PATCH", "/api/settings", {{"thumbnail_cache_enabled", "0"}});
  CHECK_EQ(api().get(sprite).status, 404);
  api().send("PATCH", "/api/settings", {{"thumbnail_cache_enabled", "1"}});
  CHECK_EQ(api().get(sprite).status, 200);
}

TEST("a video whose file changes gets a new sprite on the next scan") {
  const Json before = item("wide.mp4");
  writeVideo("wide.mp4", "480x270", 6);
  rescan(library());
  const Json after = item("wide.mp4");
  CHECK_EQ(after["id"], before["id"]);
  CHECK_EQ(shape(after), Json({10, 0.6}));
  CHECK(after["sprite"]["version"] > before["sprite"]["version"]);
}

TEST("deleting a video moves its sprite out with it and restoring brings it back") {
  const Json wide = item("wide.mp4");
  CHECK_EQ(api().send("DELETE", url(wide)).status, 200);
  CHECK(!exists(spriteOf(wide)));
  CHECK_EQ(api().get(url(wide, "/sprite")).status, 404);
  const Json entry = api().get("/api/trash").json()["items"][0];
  CHECK_EQ(api().send("POST", "/api/trash/" + entry["id"].dump() + "/restore").status, 200);
  CHECK(exists(spriteOf(wide)));
  CHECK_EQ(item("wide.mp4")["sprite"], wide["sprite"]);
}

TEST("longer videos are sampled by seeking, and still give ten distinct frames") {
  library();
  writeVideo("minute.mp4", "160x90", 70, 2);
  writeVideo("long.mp4", "160x90", 320, 1);
  rescan(library());
  for (const auto& [name, interval] : {std::pair("minute.mp4", 7), std::pair("long.mp4", 32)}) {
    const Json media = item(name);
    CHECK_EQ(shape(media), Json({10, interval}));
    // 160x90 scaled up so its short side is 240.
    CHECK_EQ(inspect(api().get(url(media, "/sprite")).body), Json({4260, 240, 10}));
  }
}

TEST("cleanup removes the sprite of a media row that no longer exists") {
  const Json tall = item("tall.mp4");
  const std::string orphan = at("thumbnails/987654.sprite.webp");
  writeFile(orphan, "x");
  Locked lock;
  performCleanup();
  CHECK(!exists(orphan) && exists(spriteOf(tall)));
}
