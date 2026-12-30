#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

TEST("a pixiv zip becomes a gif with every frame and the zip goes") {
  const std::string zip = at("1_p0.zip");
  writeFile(zip, ugoiraZip());
  const auto gif = tryConvertUgoiraZip(zip);
  CHECK_EQ(gif.value_or("nothing"), at("1_p0.gif"));
  const std::string frames = run(ffprobePath(), {"-v", "error", "-count_frames", "-show_entries", "stream=nb_read_frames", "-of", "csv=p=0", *gif});
  CHECK(parseNumber(frames).value_or(0) >= 4);
  CHECK(!exists(zip));
}

TEST("a zip with a frame that does not decode is kept, and no gif is left") {
  writeFile(at("2_p0.zip"), ugoiraZip("not a picture"));
  CHECK(!tryConvertUgoiraZip(at("2_p0.zip")));
  CHECK(exists(at("2_p0.zip")) && !exists(at("2_p0.gif")) && !exists(at("2_p0.gif.part")));
}

TEST("any other zip is left alone, also one whose names lead out of the folder") {
  const std::string frame = pngOf(8, 8, "#ff0000");
  writeFile(at("holiday.zip"), ugoiraZip());
  writeFile(at("3_p0.zip"), zipOf({{"000000.png", frame}, {"../000001.png", frame}}));
  writeFile(at("4_p0.zip"), "not a zip");
  writeFile(at("5_p0.zip"), zipOf({{"000000.png", frame}}));
  std::string damaged = ugoiraZip();
  damaged[60] ^= 1;  // in the first picture: its checksum no longer fits
  writeFile(at("6_p0.zip"), damaged);
  for (const char* name : {"holiday.zip", "3_p0.zip", "4_p0.zip", "5_p0.zip", "6_p0.zip", "missing_p0.zip"}) CHECK(!tryConvertUgoiraZip(at(name)));
  for (const char* name : {"holiday.zip", "3_p0.zip", "4_p0.zip", "5_p0.zip", "6_p0.zip"}) CHECK(exists(at(name)));
}
