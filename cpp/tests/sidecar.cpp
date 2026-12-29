#include <map>

#include "files.hpp"
#include "services/models.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerMediaRoutes, registerTagRoutes});
  return a;
}
std::string root() { return at("downloads"); }
i64 library();

void image(const std::string& name) {
  static int shade = 0;
  writePng(joinPath(root(), name), "#" + toHex(std::string(1, char(shade += 20))) + "0000");
}
void sidecar(const std::string& name, const std::string& content) {
  static i64 clock = nowMs() - 1'000'000;
  writeFile(joinPath(root(), name), content);
  // Distinct dates, so that writing it again within the same millisecond still reads as a change.
  setMtime(joinPath(root(), name), clock += 10'000);
}

const Json& firstScan() {
  static const Json job = [] {
    image("danbooru.png");
    sidecar("danbooru.png.json", R"json({"category":"danbooru","subcategory":"post","id":4242,"tag_string_artist":"david_revoy",
      "tag_string_copyright":"pepper&carrot","tag_string_character":"pepper_(pepper&carrot) carrot_(pepper&carrot)",
      "tag_string_general":"1girl witch_hat cat","tag_string_meta":"highres",
      "tag_string":"david_revoy pepper&carrot 1girl witch_hat cat highres","rating":"g",
      "source":"https://www.peppercarrot.com/en/webcomic/ep01.html"})json");
    image("gelbooru.jpg.png");
    sidecar("gelbooru.jpg.png.json", R"json({"category":"gelbooru","id":77,"tags":"1girl solo david_revoy pepper&carrot",
      "tags_artist":["david_revoy"],"tags_copyright":["pepper&carrot"],"tags_character":[],"tags_general":["1girl","solo"]})json");
    image("pixiv.png");
    sidecar("pixiv.png.json", R"json({"category":"pixiv","id":123456,"title":"Episode 1",
      "user":{"id":1,"name":"David Revoy","account":"deevad"},"tags":["オリジナル","Pepper&Carrot","witch"]})json");
    image("e621.png");
    sidecar("e621.png.json", R"json({"category":"e621","id":5,
      "tags":{"artist":["revoy"],"general":["fox"],"species":["canine"],"meta":["hi_res"],"invalid":["x"]}})json");
    image("tweet.png");
    sidecar("tweet.png.json", R"json({"category":"twitter","tweet_id":111,"author":{"name":"davidrevoy","nick":"David Revoy"},
      "user":{"name":"timeline_owner"},"hashtags":["krita"]})json");
    // The stem-named form, with fields no extractor mapping knows about.
    image("generic.png");
    sidecar("generic.json", R"json({"tags":["Blue Sky","clouds"],"artist":"Jane Doe","post_url":"https://example.org/p/9",
      "unknown":{"nested":[1,2,3]},"width":8})json");
    image("unsafe.png");
    sidecar("unsafe.png.json", R"json({"post_url":"javascript:alert(1)","source":"ftp://example.org/x","tags":["ok"]})json");
    image("malformed.png");
    sidecar("malformed.png.json", R"json({"tags": ["never", )json");
    image("plain.png");
    return scan(library());
  }();
  return job;
}
i64 library() {
  static const i64 id = [] {
    const i64 lib = addLibrary("downloads");
    attach(lib, root());
    return lib;
  }();
  return id;
}

Json detail(i64 id) { return api().get("/api/media/" + std::to_string(id)).json(); }
Json item(const std::string& name) {
  firstScan();
  return detail(sqlOne("SELECT id FROM media WHERE filename = ?", name).get<i64>());
}
/** "category:name:source", sorted. */
Json tagsOf(const Json& media) {
  Json out = Json::array();
  for (const auto& t : media["tags"]) out.push_back(t["category"].get<std::string>() + ":" + t["name"].get<std::string>() + ":" + t["source"].get<std::string>());
  return sorted(out);
}
void predict(i64 id, const std::vector<PredictedTag>& tags) {
  Locked lock;
  applyPredictedTags(id, tags);
}
}  // namespace

TEST("a sidecar adds artist and copyright tags and the source address") {
  const Json media = item("danbooru.png");
  CHECK_EQ(tagsOf(media), Json({"artist:david_revoy:meta", "character:carrot_(pepper&carrot):meta", "character:pepper_(pepper&carrot):meta",
                                "copyright:pepper&carrot:meta", "general:1girl:meta", "general:cat:meta", "general:witch_hat:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://danbooru.donmai.us/posts/4242");
  // Artist and series come first, the order the viewer groups them in.
  CHECK_EQ(Json({media["tags"][0]["category"], media["tags"][1]["category"]}), Json({"artist", "copyright"}));
}

TEST("gelbooru's tag lists map to their categories, and the post page is built from the id") {
  const Json media = item("gelbooru.jpg.png");
  CHECK_EQ(tagsOf(media), Json({"artist:david_revoy:meta", "copyright:pepper&carrot:meta", "general:1girl:meta", "general:solo:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://gelbooru.com/index.php?page=post&s=view&id=77");
}

TEST("a pixiv user becomes the artist and its tags become general tags") {
  const Json media = item("pixiv.png");
  // pixiv has no categories, but the boorus already filed one of these as a series.
  CHECK_EQ(tagsOf(media), Json({"artist:david_revoy:meta", "copyright:pepper&carrot:meta", "general:witch:meta", "general:オリジナル:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://www.pixiv.net/artworks/123456");
}

TEST("e621's tag groups map by key and skip meta and invalid") {
  const Json media = item("e621.png");
  CHECK_EQ(tagsOf(media), Json({"artist:revoy:meta", "general:canine:meta", "general:fox:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://e621.net/posts/5");
}

TEST("a tweet's author is the artist, not the timeline it was downloaded from") {
  const Json media = item("tweet.png");
  CHECK_EQ(tagsOf(media), Json::array({"artist:davidrevoy:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://x.com/davidrevoy/status/111");
}

TEST("a plain tags list gives general tags, an artist string is one name, unknown fields are ignored") {
  const Json media = item("generic.png");
  CHECK_EQ(tagsOf(media), Json({"artist:jane_doe:meta", "general:blue_sky:meta", "general:clouds:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://example.org/p/9");
}

TEST("a source address that is not http(s) is dropped") {
  const Json media = item("unsafe.png");
  CHECK_EQ(tagsOf(media), Json::array({"general:ok:meta"}));
  CHECK_EQ(media["sourceUrl"], nullptr);
}

TEST("a malformed sidecar is logged and the scan carries on") {
  CHECK_EQ(firstScan()["status"], "done");
  CHECK_EQ(firstScan()["log"], "Completed. 9 indexed, 0 unchanged, 0 removed, 1 unreadable metadata files.");
  const Json media = item("malformed.png");
  CHECK_EQ(Json({media["tags"], media["sourceUrl"]}), Json({Json::array(), nullptr}));
}

TEST("sidecars are not indexed as media") {
  CHECK_EQ(rowsIn(library()).size(), 9);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM media WHERE filename LIKE '%.json'"), 0);
}

TEST("filtering by an artist finds only their items, and artists are listed by category") {
  firstScan();
  CHECK_EQ(sorted(pluck(api().get("/api/media?tags=david_revoy&limit=100").json()["items"], "filename")),
           Json({"danbooru.png", "gelbooru.jpg.png", "pixiv.png"}));
  const Json artists = api().get("/api/tags?libraryId=" + std::to_string(library()) + "&category=artist").json();
  CHECK_EQ(pluck(artists, "name"), Json({"david_revoy", "davidrevoy", "jane_doe", "revoy"}));
  CHECK_EQ(pluck(artists, "count"), Json({3, 1, 1, 1}));
}

TEST("free-text search finds an item by its sidecar tags and still by its name") {
  firstScan();
  const auto names = [](const std::string& q) { return pluck(api().get("/api/media?limit=100&q=" + encode(q)).json()["items"], "filename"); };
  CHECK_EQ(names("witch_hat"), Json::array({"danbooru.png"}));
  CHECK_EQ(names("オリジナル"), Json::array({"pixiv.png"}));
  CHECK_EQ(names("danbooru"), Json::array({"danbooru.png"}));
}

TEST("tagging by the AI again replaces only AI tags and keeps the sidecar's") {
  const Json before = item("danbooru.png");
  const i64 id = before["id"].get<i64>();
  predict(id, {{"cat", "general", 0.9}, {"smile", "general", 0.8}});
  Json expected = tagsOf(before);
  expected.push_back("general:smile:ai");
  CHECK_EQ(tagsOf(detail(id)), sorted(expected));
  predict(id, {});
  CHECK_EQ(tagsOf(detail(id)), tagsOf(before));
}

TEST("a sidecar written next to an already indexed file is read on the next scan") {
  CHECK_EQ(tagsOf(item("plain.png")), Json::array());
  sidecar("plain.png.json", R"json({"category":"danbooru","id":9,"tag_string_artist":"late_artist"})json");
  // The malformed one hasn't changed since the first scan, so it isn't read, or counted, again.
  CHECK_EQ(scan(library())["log"], "Completed. 0 indexed, 9 unchanged, 0 removed.");
  const Json media = item("plain.png");
  CHECK_EQ(tagsOf(media), Json::array({"artist:late_artist:meta"}));
  CHECK_EQ(media["sourceUrl"], "https://danbooru.donmai.us/posts/9");
}

TEST("a changed sidecar replaces its tags, and what the user added or removed stays that way") {
  const i64 id = item("generic.png")["id"].get<i64>();
  api().send("PATCH", "/api/media/" + std::to_string(id) + "/tags", {{"add", Json::array({"favourite"})}, {"remove", Json::array({"clouds"})}});
  sidecar("generic.json", R"json({"tags":["Blue Sky","clouds","sunset"],"page_url":"https://example.org/page/10"})json");
  scan(library());
  CHECK_EQ(tagsOf(detail(id)), Json({"general:blue_sky:meta", "general:sunset:meta", "user:favourite:user"}));
  CHECK_EQ(detail(id)["sourceUrl"], "https://example.org/page/10");
}

TEST("a tag the AI also found stays, as an AI tag, when a changed sidecar drops it") {
  const i64 id = item("pixiv.png")["id"].get<i64>();
  predict(id, {{"witch", "general", 0.85}});
  CHECK(contains(dump(tagsOf(detail(id))), "general:witch:meta"));
  sidecar("pixiv.png.json", R"json({"category":"pixiv","id":123456,"user":{"id":1,"name":"David Revoy"},"tags":[]})json");
  scan(library());
  CHECK_EQ(sqlAll("SELECT mt.source, mt.confidence FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = ? AND t.name = 'witch'", id),
           Json::array({{{"source", "ai"}, {"confidence", 0.85}}}));
}
