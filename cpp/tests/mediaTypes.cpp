#include "app/settings.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

TEST("extensions map to a media type whatever their case, and unknown ones to none") {
  Locked lock;
  for (const char* ext : {".JPG", ".webp"}) CHECK_EQ(mediaTypeForExt(ext), "image");
  for (const char* ext : {".MKV", ".ts"}) CHECK_EQ(mediaTypeForExt(ext), "video");
  for (const char* ext : {".txt", ".zip", ".svg", ".html", ""}) CHECK_EQ(mediaTypeForExt(ext), "");
}

TEST("GIFs are images unless the setting says to treat them as videos") {
  Locked lock;
  CHECK_EQ(mediaTypeForExt(".gif"), "image");
  setSetting("gifs_as_videos", "1");
  CHECK_EQ(mediaTypeForExt(".GIF"), "video");
  setSetting("gifs_as_videos", "0");
  CHECK_EQ(mediaTypeForExt(".gif"), "image");
}

TEST("a .ts file counts as video only when it starts with two transport stream packets") {
  const auto check = [](const std::string& bytes) {
    writeFile(at("clip.ts"), bytes);
    return isTransportStream(at("clip.ts"));
  };
  std::string packets(188 * 2, '\0');
  packets[0] = packets[188] = 0x47;
  CHECK(check(packets));
  CHECK(!check(packets.substr(0, 100)));
  packets[188] = 0;
  CHECK(!check(packets));
  CHECK(!check("export const x = 1;\nexport const y = 2;\n"));
  CHECK(!isTransportStream(at("missing.ts")));
}
