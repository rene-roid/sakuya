#include <bit>
#include <cmath>

#include "core/process.hpp"
#include "helpers.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {

/** Just enough protobuf to write a model by hand. */
std::string varint(std::uint64_t n) {
  std::string out;
  for (; n > 127; n >>= 7) out += char(n | 128);
  return out + char(n);
}
std::string number(int field, std::uint64_t n) { return varint(field << 3) + varint(n); }
std::string bytes(int field, const std::string& b) { return varint(field << 3 | 2) + varint(b.size()) + b; }

/** ONNX for `ReduceMean(input, axes=[1,2]) / 300`, [1,448,448,3] in, [1,3] out. */
std::string channelMeanModel() {
  auto valueInfo = [](const std::string& name, const std::vector<int>& dims) {
    std::string shape;
    for (const int d : dims) shape += bytes(1, number(1, d));
    return bytes(1, name) + bytes(2, bytes(1, number(1, 1) + bytes(2, shape)));
  };
  const std::string reduceMean = bytes(1, "input") + bytes(2, "mean") + bytes(4, "ReduceMean") +
                                 bytes(5, bytes(1, "axes") + number(8, 1) + number(8, 2) + number(20, 7)) +
                                 bytes(5, bytes(1, "keepdims") + number(3, 0) + number(20, 2));
  const std::string divide = bytes(1, "mean") + bytes(1, "scale") + bytes(2, "output") + bytes(4, "Div");
  const auto raw = std::bit_cast<std::array<char, 4>>(300.0f);
  const std::string scale = number(2, 1) + bytes(4, std::string(raw.data(), raw.size())) + bytes(8, "scale");
  const std::string graph = bytes(1, reduceMean) + bytes(1, divide) + bytes(2, "channel-mean") + bytes(5, scale) +
                            bytes(11, valueInfo("input", {1, 448, 448, 3})) + bytes(12, valueInfo("output", {1, 3}));
  return number(1, 7) + bytes(8, number(2, 13)) + bytes(7, graph);
}

/**
 * A stand-in tagger: the mean of each colour over 300, so a frame of one colour scores about 0.85 on it
 * (over 255 it could land just above 1, which reads as a logit). The tagger feeds the model blue first.
 */
Api& api() {
  static Api& server = [] () -> Api& {
    writeFile(app().modelPath, channelMeanModel());
    writeFile(app().modelTagsPath, "tag_id,name,category,count\n1,blue_theme,0,10\n2,green_theme,0,10\n3,red_theme,0,10\n");
    return *new Api({registerMediaRoutes});
  }();
  return server;
}
i64 library() {
  static const i64 id = addLibrary("videos");
  return id;
}

using Scene = std::pair<const char*, double>;
std::string makeScenes(const std::string& name, const std::vector<Scene>& scenes) {
  const std::string file = joinPath(dataDir(), name);
  std::vector<std::string> args = {"-v", "error", "-y"};
  std::string concat;
  for (std::size_t i = 0; i < scenes.size(); i++) {
    args.insert(args.end(), {"-f", "lavfi", "-i", std::string("color=c=") + scenes[i].first + ":s=320x320:r=10:d=" + std::to_string(scenes[i].second)});
    concat += "[" + std::to_string(i) + "]";
  }
  concat += "concat=n=" + std::to_string(scenes.size()) + ":v=1[v]";
  args.insert(args.end(), {"-filter_complex", concat, "-map", "[v]", "-pix_fmt", "yuv420p", file});
  run(ffmpegPath(), args);
  return file;
}
/** With its thumbnail, as the scanner makes it: one frame at 30% of the way in. */
i64 addVideo(const std::string& file, bool knownDuration = true) {
  const auto duration = probeVideo(file).durationSeconds;
  const i64 id = addMedia(library(), file, {.type = "video"});
  Locked lock;
  if (knownDuration) db().run("UPDATE media SET duration_seconds = ? WHERE id = ?", duration, id);
  generateThumbnail(file, id, "video", duration);
  return id;
}
Json retag(i64 id) {
  const auto res = api().send("POST", "/api/media/" + std::to_string(id) + "/retag");
  CHECK_EQ(res.status, 200);
  const Json job = waitForJob(res.json().at("job").at("id").get<i64>());
  CHECK_EQ(job["log"], "Completed. 1 files tagged.");
  CHECK_EQ(job["status"], "done");
  return pluck(sqlAll("SELECT t.name FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = ? ORDER BY t.name", id), "name");
}
void noFramesLeft() {
  const std::string dir = joinPath(dataDir(), "video-frames");
  if (exists(dir)) CHECK_EQ(listDir(dir).size(), 0);
}

}  // namespace

TEST("spreads frames evenly between the first and last second") {
  auto times = [](std::optional<double> duration) {
    Json out = Json::array();
    for (const double t : frameTimes(duration, 5)) out.push_back(std::round(t * 1e6) / 1e6);
    return out;
  };
  CHECK_EQ(times(24), Json({3.2, 7.6, 12.0, 16.4, 20.8}));
  CHECK_EQ(times(5), Json({1.3, 1.9, 2.5, 3.1, 3.7}));
  // Too short to spare its edges: the whole length, with fewer frames.
  CHECK_EQ(times(2), Json({0.25, 0.75, 1.25, 1.75}));
  CHECK_EQ(times(0.4), Json::array({0.2}));
  // A long video costs the same five frames as a short one.
  CHECK_EQ(times(7200), Json({720.8, 2160.4, 3600.0, 5039.6, 6479.2}));
  // An unknown or empty duration gives none.
  CHECK_EQ(times(std::nullopt), Json::array());
  CHECK_EQ(times(0), Json::array());
  CHECK_EQ(times(std::nan("")), Json::array());
}

TEST("a frame with the layout and colours of one already kept is not tagged again") {
  using Indexes = std::vector<std::size_t>;
  const FrameSignature red{"0000000000000000", {200, 10, 10}}, nearRed{"000000000000000f", {205, 12, 8}},
      blue{"0000000000000000", {10, 10, 200}}, otherLayout{"ffffffff00000000", {200, 10, 10}};
  CHECK(distinctFrames({red, nearRed, blue, red, otherLayout}) == Indexes({0, 2, 4}));
  CHECK(distinctFrames({red, red, red, red, red}) == Indexes({0}));
}

TEST("signatures of real frames tell colours apart even when the layout matches") {
  Locked lock;
  std::vector<FrameSignature> frames;
  for (const char* colour : {"#c81010", "#ca1412", "#1010c8"}) {
    const std::string file = joinPath(dataDir(), std::string("signature-") + (colour + 1) + ".png");
    writeFile(file, pngOf(64, 36, colour));
    frames.push_back(frameSignature(file));
  }
  CHECK_EQ(frames[0].hash, frames[2].hash);
  CHECK(distinctFrames(frames) == std::vector<std::size_t>({0, 2}));
}

TEST("the highest confidence across frames wins") {
  const auto combined = combineFrameScores({{0.9f, 0.8f, 0.1f, 0.2f}, {0.7f, 0.3f, 0.6f, 0.1f}, {0.8f, 0.5f, 0.2f, 0.3f}});
  CHECK_EQ(combined, Json(std::vector<float>{0.9f, 0.8f, 0.6f, 0.3f}));
  const auto labels = parseLabels("tag_id,name,category,count\n1,general,9,1\n2,1girl,0,1\n3,outdoors,0,1\n4,night,0,1\n");
  Json names = Json::array();
  for (const auto& t : selectTags(combined, labels, {0.35, 0.85})) names.push_back(t.name);
  CHECK_EQ(names, Json({"general", "1girl", "outdoors"}));
}

TEST("raw logits are squashed per frame before they are compared") {
  const auto combined = combineFrameScores({{-5, 5, 0, -5}, {0.2f, 0.1f, 0.7f, 0.1f}});
  const double expected[] = {0.2, 0.993, 0.7, 0.1};
  for (std::size_t i = 0; i < 4; i++) CHECK(std::abs(combined[i] - expected[i]) < 0.0005);
  CHECK_EQ(combineFrameScores({}).size(), 0);
}

TEST("a video whose second half is another scene gains tags from both halves") {
  const i64 id = addVideo(makeScenes("two-scenes.mp4", {{"red", 3}, {"blue", 3}}));
  CHECK_EQ(retag(id), Json({"blue_theme", "red_theme"}));
  noFramesLeft();
}

TEST("a video with no known duration is tagged from its thumbnail alone") {
  const i64 id = addVideo(makeScenes("no-duration.mp4", {{"red", 3}, {"blue", 3}}), false);
  CHECK_EQ(retag(id), Json({"red_theme"}));
}

TEST("a video ffmpeg cannot decode falls back to its thumbnail") {
  const std::string file = makeScenes("broken.mp4", {{"green", 3}, {"blue", 3}});
  const i64 id = addVideo(file);
  writeFile(file, std::string(4096, '\7'));
  CHECK_EQ(retag(id), Json({"green_theme"}));
  noFramesLeft();
}

TEST("a video shorter than a second is still tagged") {
  CHECK_EQ(retag(addVideo(makeScenes("blip.mp4", {{"green", 0.4}}))), Json({"green_theme"}));
}

TEST("a tag removed by hand stays off when the video is tagged again") {
  const i64 id = addVideo(makeScenes("veto.mp4", {{"red", 3}, {"blue", 3}}));
  CHECK_EQ(retag(id), Json({"blue_theme", "red_theme"}));
  CHECK_EQ(api().send("PATCH", "/api/media/" + std::to_string(id) + "/tags", {{"remove", {"blue_theme"}}}).status, 200);
  CHECK_EQ(retag(id), Json({"red_theme"}));
}

TEST("pictures are tagged from the original, and from the thumbnail when that can't be decoded") {
  const std::string file = joinPath(dataDir(), "still.png");
  writeFile(file, pngOf(64, 64, "#0000ff"));
  const i64 id = addMedia(library(), file);
  {
    Locked lock;
    generateThumbnail(file, id, "image", {});
  }
  CHECK_EQ(retag(id), Json({"blue_theme"}));
  writeFile(file, "not a picture");
  writeFile(thumbPathFor(id), Image::fromBytes(pngOf(32, 32, "#ff0000")).webp(90));
  CHECK_EQ(retag(id), Json({"red_theme"}));
}

TEST("a hash job hashes pictures and skips the rest") {
  const std::string file = joinPath(dataDir(), "hash-me.png");
  writeFile(file, pngOf(64, 64, "#123456"));
  const i64 picture = addMedia(library(), file), gone = addMedia(library(), joinPath(dataDir(), "gone.png"));
  i64 job = 0;
  {
    Locked lock;
    CHECK(!unhashedImageIds().empty());
    job = enqueueJob("hash", "test", [=](JobHandle& handle) { return runHashJob(handle, {picture, gone}); })["id"].get<i64>();
  }
  CHECK_EQ(waitForJob(job)["log"], "Completed. 1 hashed.");
  CHECK_EQ(sqlOne("SELECT perceptual_hash || ':' || phash_b0 FROM media WHERE id = ?", picture), "0000000000000000:0");
}
