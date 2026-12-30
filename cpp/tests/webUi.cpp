#include "app/webUi.hpp"

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({});
  return a;
}
/** A script of the built UI; empty when this build has none. */
std::string script() {
  for (std::size_t i = 0; i < WEB_ASSET_COUNT; i++)
    if (startsWith(WEB_ASSETS[i].path, "/assets/") && endsWith(WEB_ASSETS[i].path, ".js") && WEB_ASSETS[i].size > 4096) return WEB_ASSETS[i].path;
  return "";
}
}  // namespace

TEST("a hashed script is sent packed or plain, and kept for good") {
  if (script().empty()) return;
  const auto plain = api().get(script(), {{"Accept-Encoding", "identity"}});
  const auto packed = api().get(script(), {{"Accept-Encoding", "gzip"}});
  CHECK_EQ(plain.header("content-encoding"), "");
  CHECK_EQ(packed.header("content-encoding"), "gzip");
  for (const auto& res : {plain, packed}) {
    CHECK(contains(res.header("content-type"), "javascript"));
    CHECK(contains(res.header("cache-control"), "immutable"));
  }
  CHECK(plain.body.size() > 4096);
}

TEST("a script of an older build is a 404, while the address of a page gets the app") {
  if (script().empty()) return;
  CHECK_EQ(api().get("/assets/page-old.js").status, 404);
  const auto page = api().get("/library/some-id");
  CHECK(contains(page.body, "<div id=\"root\">"));
  CHECK(!contains(page.header("cache-control"), "immutable"));
  CHECK_EQ(api().get("/", {{"If-None-Match", page.header("etag")}}).status, 304);
}
