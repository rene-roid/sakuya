#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

TEST("frames are spread evenly between the first and last second") {
  CHECK_EQ(frameTimes(24, 5), Json({3.2, 7.6, 12.0, 16.4, 20.8}));
  CHECK_EQ(frameTimes(5, 5), Json({1.3, 1.9, 2.5, 3.1, 3.7}));
}

TEST("a video too short to spare its edges is sampled across its whole length, with fewer frames") {
  CHECK_EQ(frameTimes(2, 5), Json({0.25, 0.75, 1.25, 1.75}));
  CHECK_EQ(frameTimes(0.4, 5), Json::array({0.2}));
}

TEST("a long video costs the same five frames as a short one") {
  CHECK_EQ(frameTimes(7200, 5), Json({720.8, 2160.4, 3600.0, 5039.6, 6479.2}));
}

TEST("an unknown or empty duration gives no frames") {
  for (const std::optional<double> duration : {std::optional<double>(), std::optional(0.0), std::optional(std::nan(""))}) CHECK(frameTimes(duration, 5).empty());
}

TEST("a frame with the layout and colours of one already kept is not used again") {
  const FrameSignature red{"0000000000000000", {200, 10, 10}}, nearRed{"000000000000000f", {205, 12, 8}}, blue{"0000000000000000", {10, 10, 200}},
      otherLayout{"ffffffff00000000", {200, 10, 10}};
  CHECK_EQ(distinctFrames({red, nearRed, blue, red, otherLayout}), Json({0, 2, 4}));
  CHECK_EQ(distinctFrames({red, red, red, red, red}), Json::array({0}));
}

TEST("signatures of real frames tell colours apart even when the layout matches") {
  std::vector<FrameSignature> frames;
  for (const char* colour : {"#c81010", "#ca1412", "#1010c8"}) {
    writePng(at("solid.png"), colour, 64, 36);
    frames.push_back(frameSignature(at("solid.png")));
  }
  CHECK_EQ(frames[0].hash, frames[2].hash);
  CHECK_EQ(distinctFrames(frames), Json({0, 2}));
}

TEST("frames are handed over in order, and gone after; a time past the end is left out") {
  CHECK(makeVideo(at("clip.mp4"), 3));
  std::vector<std::string> seen;
  withVideoFrames(at("clip.mp4"), {0.5, 1.5, 60}, [&](const std::vector<std::string>& frames) {
    seen = frames;
    for (const auto& frame : frames) CHECK_EQ(imageInfo(frame).width, 640);
  });
  CHECK_EQ(seen.size(), 2);
  for (const auto& frame : seen) CHECK(!exists(dirname(frame)));
  // Also when the one who asked fails.
  CHECK_THROWS(withVideoFrames(at("clip.mp4"), {1}, [&](const std::vector<std::string>& frames) {
    seen = frames;
    throw std::runtime_error("model failed");
  }), "model failed");
  CHECK(!exists(dirname(seen[0])));
  writeFile(at("junk.mp4"), "junk");
  std::size_t given = 9;
  withVideoFrames(at("junk.mp4"), {1}, [&](const std::vector<std::string>& frames) { given = frames.size(); });
  CHECK_EQ(given, 0);
}
