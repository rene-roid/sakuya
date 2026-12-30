#include <cmath>

#include "core/vectors.hpp"
#include "helpers.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {

std::vector<float> unit(std::vector<float> v) { return normalize(v); }

/** Descriptions the stand-in encoder has been asked to embed. */
std::vector<std::string> encoded;

/** Directions in a space of four: red, green, blue, anything else. A picture is its mean colour. */
Api& api() {
  static Api& server = [] () -> Api& {
    Locked lock;
    clipEncoder() = {[](const std::string& path) {
                       const auto mean = Image::open(path).means();
                       return unit({float(mean[0]), float(mean[1]), float(mean[2]), 0});
                     },
                     [](const std::string& query) {
                       encoded.push_back(query);
                       if (query == "red umbrella in the rain" || query == "赤い傘") return unit({1, 0, 0, 0});
                       if (query == "a green forest") return unit({0, 1, 0, 0});
                       if (query == "the blue sea") return unit({0, 0, 1, 0});
                       return unit({0, 0, 0, 1});
                     }};
    return *new Api({registerMediaRoutes, registerSystemRoutes, registerSemanticRoutes, registerDiscoverRoutes});
  }();
  return server;
}

i64 libA() {
  static const i64 id = addLibrary("a");
  return id;
}
i64 libB() {
  libA();  // the first, whichever test runs
  static const i64 id = addLibrary("b");
  return id;
}

i64 addPicture(const std::string& name, const std::string& colour, i64 library, const std::string& tag = "", const std::string& type = "image") {
  const std::string file = joinPath(dataDir(), name + ".png");
  writeFile(file, pngOf(64, 48, colour));
  const i64 id = addMedia(library, file, {.type = type});
  if (!tag.empty()) {
    sqlRun("INSERT OR IGNORE INTO tags (name, category) VALUES (?, 'general')", tag);
    sqlRun("INSERT INTO media_tags (media_id, tag_id, source) SELECT ?, id, 'user' FROM tags WHERE name = ?", id, tag);
  }
  return id;
}

Json search(const std::string& query) { return api().get("/api/media?describe=" + query).json(); }
Json names(const std::string& query) { return pluck(search(query).at("items"), "filename"); }
void setSearch(const char* on) { CHECK_EQ(api().send("PATCH", "/api/settings", {{"semantic_search_enabled", on}}).status, 200); }
Json embedded(i64 id) { return sqlOne("SELECT 1 FROM media_embeddings WHERE media_id = ?", id); }

const std::string RED = "red%20umbrella%20in%20the%20rain";
i64 red, crimson, green, redVideo;

}  // namespace

TEST("ranking follows the cosine") {
  std::vector<i64> ids;
  for (int i = 0; i < 4; i++) ids.push_back(addMedia(libB(), "/nowhere/" + std::to_string(i) + ".png"));
  Locked lock;
  // Cosines to (1, 0, 0, 0): 0.6, 1, -0.8, 0.
  saveEmbedding(ids[0], {0.6f, 0.8f, 0, 0});
  saveEmbedding(ids[1], {1, 0, 0, 0});
  saveEmbedding(ids[2], {-0.8f, 0, 0.6f, 0});
  saveEmbedding(ids[3], {0, 0, 0, 1});
  auto show = [](const std::vector<Scored>& ranked) {
    Json out = Json::array();
    for (const auto& r : ranked) out.push_back({r.id, r.score});
    return out;
  };
  // Stored as float16: 0.6 comes back as 0.60009765625.
  CHECK_EQ(show(sortScores(scoreAll({1, 0, 0, 0}))), Json({{ids[1], 1}, {ids[0], 0.60009765625}, {ids[3], 0}, {ids[2], -0.7998046875}}));
  const IdSet some({std::int32_t(ids[0]), std::int32_t(ids[2]), 999999});
  CHECK_EQ(show(sortScores(scoreAll({1, 0, 0, 0}, &some))), Json({{ids[0], 0.60009765625}, {ids[2], -0.7998046875}}));
  CHECK_THROWS(scoreAll({1, 0}), "query has 2 dims, index 4");
  CHECK_EQ(*mediaEmbedding(ids[1]), Json({1.0, 0.0, 0.0, 0.0}));
  CHECK(!mediaEmbedding(999999));
  db().run("DELETE FROM media");
  CHECK_EQ(scoreAll({1, 0, 0, 0}).ids.size(), 0);
}

TEST("a page is the best items after the cursor, ties going to the newer id") {
  const Scores ranking{{1, 2, 3, 4, 5}, {0.5f, 0.75f, 0.5f, 0.125f, 0.5f}};
  auto ids = [&](std::size_t limit, std::optional<Scored> after = {}, const std::unordered_set<i64>* skip = nullptr) {
    Json out = Json::array();
    for (const auto& r : topAfter(ranking, limit, after, skip)) out.push_back(r.id);
    return out;
  };
  CHECK_EQ(ids(2), Json({2, 5}));
  CHECK_EQ(topAfter(ranking, 1)[0].score, 0.75);
  CHECK_EQ(ids(2, Scored{0.5, 5}), Json({3, 1}));
  CHECK_EQ(ids(9, Scored{0.5, 1}), Json({4}));
  const std::unordered_set<i64> skip = {2, 3};
  CHECK_EQ(ids(9, {}, &skip), Json({5, 1, 4}));
  CHECK_EQ(ids(0), Json::array());
}

TEST("says why it cannot run until it is on, downloaded and indexed") {
  red = addPicture("red", "#e61414", libA(), "umbrella");
  crimson = addPicture("crimson", "#b4283c", libA());
  green = addPicture("green", "#14c81e", libA(), "umbrella");
  addPicture("blue", "#0a1edc", libA());
  redVideo = addPicture("red-video", "#c80a0a", libA(), "", "video");
  addPicture("red-b", "#d21e1e", libB());

  Json body = search(RED);
  CHECK_EQ(body["semantic"], Json({{"status", "disabled"}, {"embeddedCount", 0}, {"pendingCount", 6}}));
  CHECK_EQ(body["items"], Json::array());
  setSearch("1");
  CHECK_EQ(search(RED)["semantic"]["status"], "no-model");
  CHECK_EQ(api().get("/api/semantic/status").json(),
           Json({{"status", "absent"}, {"enabled", true}, {"modelSizeBytes", nullptr}, {"embeddedCount", 0}, {"pendingCount", 6}}));
  CHECK_EQ(api().send("POST", "/api/semantic/run").status, 409);

  for (const auto& f : CLIP_MODEL_FILES) writeFile(joinPath(app().clipModelsDir, f.file), "fake");
  CHECK_EQ(search(RED)["semantic"], Json({{"status", "empty"}, {"embeddedCount", 0}, {"pendingCount", 6}}));
  CHECK_EQ(encoded, Json::array());
  CHECK_EQ(api().send("POST", "/api/semantic/download").json(), Json({{"error", "Search model already downloaded"}}));
}

TEST("the job indexes every file once, videos from their thumbnail") {
  makeDirs(dirname(thumbPathFor(redVideo)));
  writeFile(thumbPathFor(redVideo), Image::fromBytes(pngOf(32, 32, "#c80a0a")).webp(90));
  // One job per library.
  const i64 job = api().send("POST", "/api/semantic/run").json().at("job").at("id").get<i64>();
  CHECK_EQ(waitForJob(job)["log"], "Completed. 5 files indexed.");
  CHECK_EQ(waitForJob(job + 1)["log"], "Completed. 1 files indexed.");
  CHECK_EQ(api().get("/api/semantic/status").json(),
           Json({{"status", "ready"}, {"enabled", true}, {"modelSizeBytes", 16}, {"embeddedCount", 6}, {"pendingCount", 0}}));
  CHECK_EQ(api().send("POST", "/api/semantic/run").json(), Json({{"error", "Every file is already indexed"}}));
}

TEST("ranks the grid by fit to the description") {
  const Json body = search(RED);
  CHECK_EQ(body["semantic"], Json({{"status", "ready"}, {"embeddedCount", 6}, {"pendingCount", 0}}));
  CHECK_EQ(body["total"], 6);
  CHECK_EQ(pluck(body["items"], "filename"), Json({"red-video.png", "red.png", "red-b.png", "crimson.png", "green.png", "blue.png"}));
  CHECK_EQ(names("the%20blue%20sea&limit=1"), Json({"blue.png"}));
}

TEST("pages through the ranking with a cursor") {
  Json seen = Json::array();
  std::string cursor;
  for (int i = 0; i < 4; i++) {
    const Json page = search("a%20green%20forest&limit=2" + (cursor.empty() ? "" : "&cursor=" + cursor));
    for (const auto& item : page["items"]) seen.push_back(item["filename"]);
    if (i > 0) CHECK(page["total"].is_null());
    if (page["nextCursor"].is_null()) break;
    cursor = page["nextCursor"].get<std::string>();
  }
  CHECK_EQ(seen, Json({"green.png", "crimson.png", "red-b.png", "blue.png", "red.png", "red-video.png"}));
  CHECK_EQ(api().get("/api/media?describe=x&cursor=" + base64UrlEncode("[\"a\",1]")).status, 400);
}

TEST("goes together with the library, type, tag and text filters") {
  CHECK_EQ(names(RED + "&type=image"), Json({"red.png", "red-b.png", "crimson.png", "green.png", "blue.png"}));
  CHECK_EQ(names(RED + "&libraryId=" + std::to_string(libB())), Json({"red-b.png"}));
  CHECK_EQ(names(RED + "&tags=umbrella"), Json({"red.png", "green.png"}));
  CHECK_EQ(names(RED + "&q=crimson"), Json({"crimson.png"}));
  CHECK_EQ(api().get("/api/media/ids?describe=" + RED + "&tags=umbrella").json(), Json({{"ids", {red, green}}, {"total", 2}}));
}

TEST("takes any language, and an empty description is the normal grid") {
  const Json body = search(encode("赤い傘"));
  CHECK_EQ(body["semantic"]["status"], "ready");
  CHECK_EQ(pluck(body["items"], "filename"), Json({"red-video.png", "red.png", "red-b.png", "crimson.png", "green.png", "blue.png"}));
  const Json plain = search("%20&sort=name");
  CHECK(!plain.contains("semantic"));
  CHECK_EQ(pluck(plain["items"], "filename"), Json({"blue.png", "crimson.png", "green.png", "red-b.png", "red-video.png", "red.png"}));
}

TEST("embeds a description once however many pages are read") {
  {
    Locked lock;
    clearDescriptionCache();
    encoded.clear();
  }
  search("the%20blue%20sea&limit=1");
  search("The%20Blue%20Sea&limit=2");
  CHECK_EQ(encoded, Json({"the blue sea"}));
}

TEST("a deleted file leaves the ranking and its embedding goes with it") {
  {
    Locked lock;
    removeMediaRows({crimson});
  }
  CHECK_EQ(names(RED + "&type=image"), Json({"red.png", "red-b.png", "green.png", "blue.png"}));
  CHECK(embedded(crimson).is_null());
}

TEST("new files are indexed after a scan when it is on") {
  const i64 orange = addPicture("orange", "#f07800", libA());
  {
    Locked lock;
    dispatchAfterScan(libA());
  }
  const Json job = sqlAll("SELECT id, label FROM jobs WHERE type = 'embeddings' ORDER BY id DESC LIMIT 1").at(0);
  CHECK_EQ(job["label"], "Index for search: a");
  waitForJob(job["id"].get<i64>());
  CHECK(!embedded(orange).is_null());
}

TEST("more like this blends pictures that look alike into those with shared tags, tags alone when off") {
  const i64 source = addPicture("like-src", "#fa0000", libA(), "rare_hat");
  const i64 tagTwin = addPicture("like-tag-twin", "#0000fa", libA(), "rare_hat");
  const i64 lookAlike = addPicture("like-look-alike", "#f50505", libA());
  waitForJob(api().send("POST", "/api/semantic/run").json().at("job").at("id").get<i64>());

  const std::string url = "/api/discover/like/" + std::to_string(source);
  Json like = api().get(url + "?limit=4").json();
  CHECK_EQ(like["ranking"], "visual");
  Json ids = pluck(like["items"], "id");
  // Each leads one list, so they tie and the newer goes first.
  CHECK_EQ(ids.size(), 4);
  CHECK_EQ(Json({ids[0], ids[1]}), Json({lookAlike, tagTwin}));

  // A hidden item stays out of the look-alikes too.
  api().send("POST", "/api/discover/feedback", {{"mediaId", lookAlike}, {"hidden", true}});
  for (const auto& id : pluck(api().get(url + "?limit=4").json()["items"], "id")) CHECK(id != lookAlike && id != source);
  api().send("POST", "/api/discover/feedback", {{"mediaId", lookAlike}, {"hidden", false}});

  setSearch("0");
  like = api().get(url).json();
  CHECK_EQ(like["ranking"], "tags");
  CHECK_EQ(pluck(like["items"], "id"), Json({tagTwin}));
}
