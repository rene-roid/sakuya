#include "core/crypto.hpp"
#include "core/url.hpp"
#include "core/zip.hpp"
#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

static const NoApp noApp(__FILE__);

TEST("SHA-1 of the published examples, and of lengths around a block") {
  CHECK_EQ(sha1Hex(""), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
  CHECK_EQ(sha1Hex("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d");
  CHECK_EQ(sha1Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"), "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
  CHECK_EQ(sha1Hex(std::string(1'000'000, 'a')), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

TEST("web addresses come out as a browser writes them, anything else is refused") {
  const auto url = [](const char* text) { return orNull(httpUrl(text)); };
  CHECK_EQ(url("HTTPS://Ex.org"), "https://ex.org/");
  CHECK_EQ(url("http://a.b/\u00e9 x?q=\u00e9 '#f g"), "http://a.b/%C3%A9%20x?q=%C3%A9%20%27#f%20g");
  CHECK_EQ(url("https://x.y:443/a/../b"), "https://x.y/b");
  CHECK_EQ(url("http:\\\\a.b\\c"), "http://a.b/c");
  CHECK_EQ(url("https://a.b/%zz{}|^`"), "https://a.b/%zz%7B%7D|%5E%60");
  CHECK_EQ(url("https://m\u00fcnchen.de/x"), "https://xn--mnchen-3ya.de/x");
  CHECK_EQ(url("https://u:p@h.x/"), "https://u:p@h.x/");
  CHECK_EQ(url("http://[::1]:80/"), "http://[::1]/");
  for (const char* bad : {"https://", "http://a b/", "javascript:alert(1)", "ftp://a.b/", "nonsense", ""}) CHECK_EQ(url(bad), nullptr);
}

TEST("a zip gives back its files, and damage is noticed") {
  const std::string text(5000, 'x');
  writeFile(at("plain.zip"), zipOf({{"a.txt", "hello"}, {"dir/", ""}, {"dir/b.txt", text}}));
  ZipFile zip(at("plain.zip"));
  CHECK_EQ(zip.entries().size(), 3);
  CHECK_EQ(zip.read(zip.entries()[0]), "hello");
  CHECK(zip.entries()[1].isDir);
  CHECK(zip.read(zip.entries()[2]) == text);

  // Packed with "deflate", by Python: 26 letters over and over, which takes references and Huffman codes.
  const auto packed = base64UrlDecode(
      "UEsDBBQAAAAIAAAAIQDHv2RglgAAALgLAAAFAAAAbC50eHTtzosVwyAIQNFZjajE4AeVGDJ92znKG-Cd65w7PETM1IaoT1eXN9J4Ak13siK_eUHVLGkGBo"
      "YRF25ynHYBIbhr1HEFnQX9szphOHTL5N7qr9Z5ytYjIPX1eCxTwzU01htIoOzEjjauOL5nDjNJ1gorv4zKp5sUnkHxlX4lrzIaZYzgD_fL1KY2talNbWpT"
      "m9rUpv4j9QdQSwECFAMUAAAACAAAACEAx79kYJYAAAC4CwAABQAAAAAAAAAAAAAAgAEAAAAAbC50eHRQSwUGAAAAAAEAAQAzAAAAuQAAAAAA");
  writeFile(at("packed.zip"), *packed);
  ZipFile deflated(at("packed.zip"));
  std::string letters;
  for (int i = 0; i < 3000; i++) letters += char('a' + (i * i / 7) % 26);
  CHECK(deflated.read(deflated.entries()[0]) == letters);

  std::string damaged = readFile(at("plain.zip"));
  damaged[36] ^= 1;
  writeFile(at("plain.zip"), damaged);
  ZipFile bad(at("plain.zip"));
  bool failed = false;
  try {
    bad.read(bad.entries()[0]);
  } catch (const std::exception&) {
    failed = true;
  }
  CHECK(failed);
}

TEST("looking for a file tells one that is gone from one that can't be looked at") {
  writeFile(at("here"), "x");
  CHECK(lookFor(at("here")) == Presence::There);
  CHECK(lookFor(at("not here")) == Presence::Gone);
  CHECK(lookFor(at("here/below")) == Presence::Gone);
  if (isRoot()) return;
  makeDirs(at("locked"));
  const Mode none(at("locked"), 0);
  std::string why;
  CHECK(lookFor(at("locked/x"), &why) == Presence::Unknown);
  CHECK(!why.empty());
}
