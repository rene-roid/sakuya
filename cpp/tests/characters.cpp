#include <cmath>

#include "core/vectors.hpp"
#include "helpers.hpp"
#include "routes/routes.hpp"
#include "services/characterClusters.hpp"
#include "services/characterDetector.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"
#include "services/tags.hpp"

using namespace sakuya;
using namespace sakuya::test;

// Made-up embeddings only, so that no test needs the real models.
namespace {

constexpr std::size_t DIMS = 768;
using Vec = std::vector<float>;

/** A direction of its own for every seed. */
Vec randomUnit(i64 seed) {
  Vec v(DIMS);
  for (float& x : v) {
    seed = (seed * 1103515245 + 12345) % 2147483648;
    x = float(double(seed) / 2147483648.0 - 0.5);
  }
  return normalize(v);
}
/** a * x + b * y */
Vec mix(const Vec& x, double a, const Vec& y, double b) {
  Vec out(DIMS);
  for (std::size_t i = 0; i < DIMS; i++) out[i] = float(a * x[i] + b * y[i]);
  return out;
}
double cosine(const Vec& a, const Vec& b) { return dot(a.data(), b.data(), DIMS); }
/** The part of `v` at a right angle to `base`, length 1. */
Vec across(const Vec& v, const Vec& base) { return normalize(mix(v, 1, base, -cosine(base, v))); }
/**
 * `base` turned toward `toward` until their cosine is `c`. The CCIP difference is (1 - c) / 2: at 0.9 it is
 * 0.05 (the same character), at 0.6 it is 0.2 (not).
 */
Vec near(const Vec& base, const Vec& toward, double c) { return mix(base, c, across(toward, base), std::sqrt(1 - c * c)); }

const CcipParams CCIP;
const ClusterParams PARAMS{0.1, 0.1, 0.13, 2, 0.5, 0.5};

Api& api() {
  static Api& server = *new Api({registerCharacterRoutes, registerMediaRoutes, registerTagRoutes});
  return server;
}
Json get(const std::string& path) { return api().get(path).json(); }
Reply post(const std::string& path, const Json& body = nullptr) { return api().send("POST", path, body); }
std::string S(i64 id) { return std::to_string(id); }

i64 addPage() {
  static const i64 library = addLibrary("chars");
  static int n = 0;
  const std::string file = joinPath(dataDir(), "page-" + std::to_string(++n) + ".png");
  writeFile(file, pngOf(400, 200, "#c85028"));
  return addMedia(library, file, {.createdAt = 1000 + n});
}
std::vector<i64> detect(i64 media, const std::vector<Vec>& embeddings) {
  std::vector<DetectedCharacter> found;
  for (std::size_t i = 0; i < embeddings.size(); i++) found.push_back({{0.1 + double(i) * 0.4, 0.2, 0.3, 0.5}, 0.9 - double(i) / 10, embeddings[i]});
  Locked lock;
  return saveDetections(media, found);
}
Json place(const std::vector<i64>& ids) {
  Locked lock;
  const auto done = clusterDetections(ids, CCIP);
  return {done.assigned, done.created};
}
/** [media, source] of every link of a tag. */
Json linksOf(const std::string& tag) {
  Json out = Json::array();
  for (const auto& r : sqlAll("SELECT mt.media_id AS m, mt.source AS s FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE t.name = ? ORDER BY m", tag))
    out.push_back({r["m"], r["s"]});
  return out;
}
/** [media, source, confidence] */
Json scoredLinksOf(const std::string& tag) {
  Json out = Json::array();
  for (const auto& r : sqlAll("SELECT mt.media_id AS m, mt.source AS s, mt.confidence AS c FROM media_tags mt JOIN tags t ON t.id = mt.tag_id"
                              " WHERE t.name = ? ORDER BY m", tag))
    out.push_back({r["m"], r["s"], r["c"]});
  return out;
}
Json allFrom(const std::vector<i64>& media, const char* source) {
  Json out = Json::array();
  for (const i64 m : media) out.push_back({m, source});
  return out;
}
i64 tagNamed(const std::string& name, const std::string& category) {
  Locked lock;
  return upsertTag(name, category);
}
void tagMedia(i64 media, const std::string& name, const std::string& category) {
  sqlRun("INSERT INTO media_tags (media_id, tag_id, confidence, source) VALUES (?, ?, 0.9, 'ai')", media, tagNamed(name, category));
}
void recount(const std::string& name) {
  Locked lock;
  refreshUsageCounts({*findTag(name)});
}
i64 characterOf(i64 detection) { return sqlOne("SELECT character_id FROM character_detections WHERE id = ?", detection).get<i64>(); }
Json characterCount() { return sqlOne("SELECT COUNT(*) FROM characters"); }
Json groupsOf(const ClusterResult& result) {
  Json out = Json::array();
  for (const auto& g : result.created) out.push_back(sorted(Json(g)));
  return out;
}

struct Named {
  i64 id;
  std::vector<i64> detections;
};
/** One face near a direction of its own on each of these, grouped. */
Named group(i64 seed, const std::vector<i64>& media, double c = 0.93) {
  const Vec base = randomUnit(seed);
  std::vector<i64> ids;
  for (std::size_t i = 0; i < media.size(); i++) ids.push_back(detect(media[i], {near(base, randomUnit(seed + 10 + i64(i)), c)}).at(0));
  place(ids);
  return {characterOf(ids[0]), ids};
}
Named namedGroup(const std::string& name, i64 seed, const std::vector<i64>& media) {
  Named made = group(seed, media);
  CHECK_EQ(post("/api/characters/" + S(made.id) + "/name", {{"name", name}}).status, 200);
  return made;
}
i64 newFace(i64 seed, i64 nearSeed) {
  const i64 media = addPage();
  place(detect(media, {near(randomUnit(seed), randomUnit(nearSeed), 0.93)}));
  return media;
}

const Vec PEPPER = randomUnit(100), CARROT = randomUnit(200);
const std::string PEPPER_TAG = "pepper_(pepper&carrot)";
i64 p1, p2, p3, p4, p5, c1, c2, lone, pepperChar, carrotChar, groupPepper, groupCarrot, loneDetection, p4Detection;

}  // namespace

// --- Grouping --------------------------------------------------------------------------------------------

TEST("the nearest neighbour picks the closer character") {
  const Vec a = randomUnit(1), b = randomUnit(2);
  // Within 0.2 of both characters (0.11 and 0.18), nearer to a.
  const Vec between = near(normalize(mix(a, 1, b, 1)), a, 0.995);
  const Vec likeA = near(a, randomUnit(3), 0.9), likeB = near(b, randomUnit(4), 0.9);
  ClusterParams wide = PARAMS;
  wide.assignThreshold = 0.2;
  const auto out = clusterIncrementally({{1, a.data(), 10}, {2, b.data(), 20}, {3, likeA.data(), {}}, {4, likeB.data(), {}}, {5, between.data(), {}}},
                                        DIMS, {3, 4, 5}, wide);
  CHECK_EQ(out.assigned, Json({{3, 10}, {4, 20}, {5, 10}}));
  CHECK_EQ(groupsOf(out), Json::array());
}

TEST("linked new detections form a group; a lone one stays unassigned") {
  const Vec a = randomUnit(1), c = randomUnit(5), likeC = near(c, randomUnit(6), 0.9), other = randomUnit(8);
  const auto out = clusterIncrementally({{1, a.data(), 10}, {2, c.data(), {}}, {3, likeC.data(), {}}, {4, other.data(), {}}}, DIMS, {3, 4}, PARAMS);
  CHECK_EQ(out.assigned.size(), 0);
  CHECK_EQ(groupsOf(out), Json::parse("[[2,3]]"));
}

TEST("a chain of close links does not drift into one group") {
  // Six points along an arc, each 0.09 from the next (within 0.1) but the ends far apart. The gap inside a
  // pair is a hair smaller than the one between pairs: with all of them equal, rounding would pick the order.
  const Vec a = randomUnit(1), o = across(randomUnit(2), a);
  const double step = std::acos(1 - 2 * 0.09);
  std::vector<Vec> points;
  for (int k = 0; k < 6; k++) {
    const double angle = (k - (k % 2) * 0.001) * step;
    points.push_back(mix(a, std::cos(angle), o, std::sin(angle)));
  }
  std::vector<ClusterNode> nodes;
  for (int k = 0; k < 6; k++) nodes.push_back({k + 1, points[k].data(), {}});
  ClusterParams unchecked = PARAMS;
  unchecked.mergeLimit = 1;
  CHECK_EQ(groupsOf(clusterIncrementally(nodes, DIMS, {1, 2, 3, 4, 5, 6}, unchecked)), Json::parse("[[1,2,3,4,5,6]]"));
  CHECK_EQ(groupsOf(clusterIncrementally(nodes, DIMS, {1, 2, 3, 4, 5, 6}, PARAMS)), Json::parse("[[1,2],[3,4],[5,6]]"));
}

TEST("a detection close to two characters never merges them") {
  const Vec a = randomUnit(1), b = randomUnit(2), mid = normalize(mix(a, 1, b, 1));
  const Vec first = near(mid, a, 0.97), second = near(mid, b, 0.97);
  const auto out = clusterIncrementally({{1, first.data(), 10}, {2, second.data(), 20}, {3, mid.data(), {}}}, DIMS, {3}, PARAMS);
  CHECK_EQ(out.assigned.size(), 1);
  CHECK_EQ(out.created.size(), 0);
}

TEST("boxes over the threshold, overlapping ones dropped, in the picture's own pixels") {
  // Three anchors: two on the same figure and one elsewhere that sticks out; a fourth scores too low.
  const std::vector<float> output = {100, 104, 600, 300, /* cx */ 100, 100, 320, 300, /* cy */ 80, 80, 120, 50, /* w */
                                     120, 120, 200, 50, /* h */ 0.6f, 0.9f, 0.5f, 0.3f /* score */};
  const auto boxes = decodeYolo(output.data(), 5, 4, 0.324, 1280, 320);
  CHECK_EQ(boxes.size(), 2);
  CHECK_EQ(Json({boxes[0].x0, boxes[0].y0, boxes[0].x1, boxes[0].y1}), Json({128.0, 20.0, 288.0, 80.0}));
  CHECK_EQ(Json({boxes[1].x0, boxes[1].y0, boxes[1].x1, boxes[1].y1}), Json({1080.0, 110.0, 1280.0, 210.0}));
}

// --- The API ---------------------------------------------------------------------------------------------

TEST("detections group into unnamed characters, with counts and covers") {
  for (i64* id : {&p1, &p2, &p3, &c1, &c2, &lone}) *id = addPage();
  std::vector<i64> all;
  auto add = [&](i64 media, const std::vector<Vec>& faces) {
    const auto ids = detect(media, faces);
    all.insert(all.end(), ids.begin(), ids.end());
    return ids;
  };
  add(p1, {near(PEPPER, randomUnit(11), 0.92)});
  add(p2, {near(PEPPER, randomUnit(12), 0.92)});
  const auto both = add(p3, {near(PEPPER, randomUnit(13), 0.92), near(CARROT, randomUnit(14), 0.92)});
  add(c1, {near(CARROT, randomUnit(15), 0.92)});
  add(c2, {});
  loneDetection = add(lone, {randomUnit(300)}).at(0);
  groupPepper = both.at(0);
  groupCarrot = both.at(1);
  CHECK_EQ(place(all), Json({0, 2}));

  const Json list = get("/api/characters");
  CHECK_EQ(list["named"], Json::array());
  CHECK_EQ(list["suggested"], Json::array());
  const Json& unnamed = list["unnamed"];
  CHECK_EQ(pluck(unnamed, "mediaCount"), Json({3, 2}));
  CHECK_EQ(pluck(unnamed, "detectionCount"), Json({3, 2}));
  CHECK_EQ(pluck(unnamed, "name"), Json({nullptr, nullptr}));
  CHECK_EQ(list["unassignedCount"], 1);
  pepperChar = unnamed[0]["id"].get<i64>();
  carrotChar = unnamed[1]["id"].get<i64>();
  // The best-scoring detection until one is chosen.
  CHECK_EQ(unnamed[0]["coverDetectionId"], all[0]);
  CHECK_EQ(unnamed[0]["coverUrl"], "/api/characters/crops/" + S(all[0]));
  CHECK_EQ(get("/api/characters/status"), Json({{"status", "absent"},
                                                {"enabled", false},
                                                {"modelSizeBytes", nullptr},
                                                {"pendingCount", 0},
                                                {"detectionCount", 6},
                                                {"characterCount", 2}}));
}

TEST("scanning the same media again adds nothing") {
  CHECK_EQ(detect(p1, {PEPPER}), Json::array());
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM character_detections"), 6);
}

TEST("a group whose solo pictures mostly carry one character tag gets it suggested") {
  for (const i64 media : {p1, p2, p3}) tagMedia(media, "solo", "general");
  tagMedia(p1, PEPPER_TAG, "character");
  tagMedia(p2, PEPPER_TAG, "character");
  const Json list = get("/api/characters");
  CHECK_EQ(pluck(list["suggested"], "id"), Json({pepperChar}));
  CHECK_EQ(list["suggested"][0]["suggestion"], Json({{"tag", PEPPER_TAG}, {"displayName", nullptr}, {"mediaCount", 2}, {"soloCount", 3}}));
  CHECK_EQ(pluck(list["unnamed"], "id"), Json({carrotChar}));
}

TEST("accepting the suggestion names the character and links every member") {
  const Json named = post("/api/characters/" + S(pepperChar) + "/accept-suggestion").json();
  CHECK_EQ(Json({named["id"], named["name"], named["suggestion"], named["mediaCount"]}), Json({pepperChar, PEPPER_TAG, nullptr, 3}));
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3}, "character"));
  CHECK_EQ(sqlAll("SELECT category, usage_count FROM tags WHERE name = ?", PEPPER_TAG), Json::parse(R"([{"category":"character","usage_count":3}])"));
  const auto refused = post("/api/characters/" + S(carrotChar) + "/accept-suggestion");
  CHECK_EQ(refused.status, 409);
  CHECK_EQ(refused.json(), Json({{"error", "This character has no name suggestion"}}));
}

TEST("a retag keeps character links") {
  for (const i64 media : {p1, p2, p3}) {
    Locked lock;
    applyPredictedTags(media, {});
  }
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3}, "character"));
  CHECK_EQ(linksOf("solo"), Json::array());
}

TEST("naming makes a character tag, but never takes over a general one") {
  tagNamed("carrot", "general");
  const std::string url = "/api/characters/" + S(carrotChar) + "/name";
  const auto refused = post(url, {{"name", "Carrot"}});
  CHECK_EQ(refused.status, 409);
  CHECK_EQ(refused.json(), Json({{"error", "“carrot” is already a general tag. Pick another name, like carrot_(character)."}}));
  CHECK_EQ(post(url, {{"name", "  "}}).json(), Json({{"error", "Name is required"}}));
  CHECK_EQ(post(url, {{"name", ""}}).status, 400);

  CHECK_EQ(post(url, {{"name", "Carrot (cat)"}}).json()["name"], "carrot_(cat)");
  CHECK_EQ(sqlOne("SELECT category FROM tags WHERE name = 'carrot_(cat)'"), "character");
  CHECK_EQ(linksOf("carrot_(cat)"), allFrom({p3, c1}, "character"));
  CHECK_EQ(linksOf("carrot"), Json::array());
  CHECK_EQ(sorted(pluck(get("/api/media?tags=carrot_(cat)")["items"], "id")), Json({p3, c1}));
}

TEST("a new detection of a named character is assigned and linked") {
  p4 = addPage();
  p4Detection = detect(p4, {near(PEPPER, randomUnit(16), 0.93)}).at(0);
  CHECK_EQ(place({p4Detection}), Json({1, 0}));
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3, p4}, "character"));
}

TEST("a rejection keeps the detection off that character in later runs") {
  const Json rejected = post("/api/character-detections/" + S(p4Detection) + "/reject").json();
  CHECK_EQ(Json({rejected["assignment"], rejected["characterId"], rejected["characterName"]}), Json({"rejected", pepperChar, nullptr}));
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3}, "character"));
  p5 = addPage();
  place({detect(p5, {near(PEPPER, randomUnit(17), 0.93)}).at(0), p4Detection});
  const Json faces = get("/api/media/" + S(p4) + "/detections");
  CHECK_EQ(pluck(faces, "assignment"), Json({"rejected"}));
  CHECK_EQ(pluck(faces, "characterId"), Json({pepperChar}));
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3, p5}, "character"));
}

TEST("detections of one item carry their box, score and character name") {
  CHECK_EQ(dump(get("/api/media/" + S(p3) + "/detections")),
           "[{\"id\":" + S(groupPepper) + ",\"mediaId\":" + S(p3) + ",\"bbox\":{\"x\":0.1,\"y\":0.2,\"w\":0.3,\"h\":0.5},\"score\":0.9,\"characterId\":" +
               S(pepperChar) + ",\"characterName\":\"" + PEPPER_TAG + "\",\"characterDisplayName\":null,\"assignment\":\"auto\",\"cropUrl\":\"/api/characters/crops/" +
               S(groupPepper) + "\"},{\"id\":" + S(groupCarrot) + ",\"mediaId\":" + S(p3) + ",\"bbox\":{\"x\":0.5,\"y\":0.2,\"w\":0.3,\"h\":0.5},\"score\":0.8,\"characterId\":" +
               S(carrotChar) + ",\"characterName\":\"carrot_(cat)\",\"characterDisplayName\":null,\"assignment\":\"auto\",\"cropUrl\":\"/api/characters/crops/" +
               S(groupCarrot) + "\"}]");
}

TEST("choosing a cover, and hiding") {
  CHECK_EQ(post("/api/characters/" + S(pepperChar) + "/cover", {{"detectionId", groupCarrot}}).status, 400);
  CHECK_EQ(post("/api/characters/" + S(pepperChar) + "/cover", {{"detectionId", groupPepper}}).json()["coverUrl"], "/api/characters/crops/" + S(groupPepper));
  post("/api/characters/" + S(carrotChar) + "/hidden", {{"hidden", true}});
  CHECK_EQ(pluck(get("/api/characters")["named"], "id"), Json({pepperChar}));
  const Json all = get("/api/characters?hidden=1")["named"];
  CHECK_EQ(pluck(all, "id"), Json({pepperChar, carrotChar}));
  CHECK_EQ(pluck(all, "hidden"), Json({false, true}));
  // The tag stays.
  CHECK_EQ(linksOf("carrot_(cat)"), allFrom({p3, c1}, "character"));
}

TEST("one character's media, with its detections") {
  const Json page = get("/api/characters/" + S(pepperChar) + "/media?limit=3");
  CHECK_EQ(page["character"]["id"], pepperChar);
  CHECK_EQ(page["total"], 4);
  CHECK_EQ(pluck(page["items"], "id"), Json({p5, p3, p2}));
  CHECK_EQ(page["nextOffset"], 3);
  CHECK_EQ(pluck(page["detections"], "mediaId"), Json({p2, p3, p5}));
  const Json rest = get("/api/characters/" + S(pepperChar) + "/media?limit=3&offset=3");
  CHECK_EQ(pluck(rest["items"], "id"), Json({p1}));
  CHECK(rest["nextOffset"].is_null());
  CHECK_EQ(api().get("/api/characters/" + S(pepperChar) + "/media?limit=0").status, 400);
}

TEST("a face is served as a webp of its box, which is kept") {
  const auto res = api().get("/api/characters/crops/" + S(groupCarrot));
  CHECK_EQ(res.status, 200);
  CHECK_EQ(res.header("content-type"), "image/webp");
  const Image crop = Image::fromBytes(res.body);
  CHECK_EQ(Json({crop.width(), crop.height()}), Json({120, 100}));
  CHECK(exists(joinPath(characterCropDirFor(p3), S(groupCarrot) + ".webp")));
  CHECK_EQ(api().get("/api/characters/crops/999999").json(), Json({{"error", "Detection not found"}}));
}

TEST("a merge moves detections") {
  const Json merged = post("/api/characters/" + S(carrotChar) + "/merge", {{"into", pepperChar}}).json();
  CHECK_EQ(Json({merged["id"], merged["name"], merged["mediaCount"], merged["detectionCount"]}), Json({pepperChar, PEPPER_TAG, 5, 6}));
  CHECK_EQ(api().get("/api/characters/" + S(carrotChar)).status, 404);
  CHECK_EQ(linksOf("carrot_(cat)"), Json::array());
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3, c1, p5}, "character"));
  // The rejection moved along and still holds.
  CHECK_EQ(get("/api/media/" + S(p4) + "/detections")[0]["assignment"], "rejected");
  CHECK_EQ(post("/api/characters/" + S(pepperChar) + "/merge", {{"into", pepperChar}}).status, 400);
}

TEST("a detection can be put in a character by hand") {
  const Json assigned = post("/api/character-detections/" + S(loneDetection) + "/assign", {{"characterId", pepperChar}}).json();
  CHECK_EQ(Json({assigned["assignment"], assigned["characterName"]}), Json({"user", PEPPER_TAG}));
  CHECK_EQ(linksOf(PEPPER_TAG), allFrom({p1, p2, p3, c1, lone, p5}, "character"));
}

TEST("deleting media removes its detections and cut-outs") {
  {
    Locked lock;
    removeMediaRows({p3});
  }
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM character_detections WHERE media_id = ?", p3), 0);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM character_scans WHERE media_id = ?", p3), 0);
  waitUntil([] { return !exists(characterCropDirFor(p3)); });
  CHECK(sqlOne("SELECT cover_detection_id FROM characters WHERE id = ?", pepperChar).is_null());
}

TEST("the job says where to download the models when they are missing") {
  const i64 waiting = addPage();
  CHECK_EQ(get("/api/characters/status")["pendingCount"], 1);
  CHECK_EQ(post("/api/characters/run").json(), Json({{"error", "Character models not downloaded"}}));
  i64 id = 0;
  {
    Locked lock;
    CHECK_EQ(unscannedMediaIds(), Json({waiting}));
    id = enqueueJob("characters", "test", [=](JobHandle& job) { return runCharacterJob(job, {waiting}); })["id"].get<i64>();
  }
  const Json job = waitForJob(id);
  CHECK_EQ(job["status"], "error");
  CHECK_EQ(job["log"], "Error: Character models are not downloaded. Download them in Settings > AI Tagging first.");
}

TEST("a named character carries what its tag implies, and drops it when renamed") {
  const std::vector<i64> media = {addPage(), addPage()};
  const Named saffron = namedGroup("saffron_(pepper&carrot)", 900, media);
  CHECK_EQ(post("/api/tag-relations/implications", {{"tag", "saffron_(pepper&carrot)"}, {"implies", "pepper&carrot"}, {"category", "copyright"}}).status, 200);
  CHECK_EQ(linksOf("pepper&carrot"), allFrom(media, "implied"));
  const i64 later = newFace(900, 920);
  CHECK_EQ(linksOf("pepper&carrot"), allFrom({media[0], media[1], later}, "implied"));
  post("/api/characters/" + S(saffron.id) + "/name", {{"name", "saffron_the_witch"}});
  CHECK_EQ(linksOf("saffron_(pepper&carrot)"), Json::array());
  CHECK_EQ(linksOf("pepper&carrot"), Json::array());
}

// --- The Characters tab ----------------------------------------------------------------------------------

namespace {
std::vector<i64> miraMedia, zedMedia;
Named mira, zed;
}  // namespace

TEST("renaming changes the display name, not the tag, and character tags with no group are listed") {
  miraMedia = {addPage(), addPage(), addPage()};
  mira = group(400, miraMedia, 0.92);
  CHECK_EQ(post("/api/characters/" + S(mira.id) + "/name", {{"name", "Mira"}}).json()["name"], "mira");
  CHECK_EQ(api().send("PATCH", "/api/tags/mira", {{"displayName", "Mira Lune"}}).status, 200);
  const Json summary = get("/api/characters/" + S(mira.id));
  CHECK_EQ(Json({summary["name"], summary["displayName"], summary["mediaCount"]}), Json({"mira", "Mira Lune", 3}));
  CHECK_EQ(get("/api/media/" + S(miraMedia[0]) + "/detections")[0]["characterDisplayName"], "Mira Lune");
  CHECK_EQ(linksOf("mira"), allFrom(miraMedia, "character"));

  tagMedia(miraMedia[0], "wd_only_(series)", "character");
  recount("wd_only_(series)");
  CHECK_EQ(get("/api/characters")["tagOnly"], Json::parse(R"j([{"name":"wd_only_(series)","category":"character","displayName":null,"count":1}])j"));
}

TEST("dismissing a suggestion moves the group to unnamed and keeps it there") {
  zedMedia = {addPage(), addPage(), addPage()};
  zed = group(500, zedMedia, 0.92);
  for (const i64 media : zedMedia) tagMedia(media, "solo", "general");
  tagMedia(zedMedia[0], "zed_(game)", "character");
  tagMedia(zedMedia[1], "zed_(game)", "character");
  recount("zed_(game)");
  Json list = get("/api/characters");
  CHECK_EQ(pluck(list["suggested"], "id"), Json({zed.id}));
  CHECK_EQ(list["suggested"][0]["suggestion"]["tag"], "zed_(game)");
  CHECK_EQ(pluck(list["tagOnly"], "name"), Json({"zed_(game)", "wd_only_(series)"}));
  CHECK_EQ(pluck(list["tagOnly"], "count"), Json({2, 1}));

  const std::string url = "/api/characters/" + S(zed.id);
  const Json dismissed = post(url + "/dismiss-suggestion").json();
  CHECK_EQ(Json({dismissed["id"], dismissed["name"], dismissed["suggestion"]}), Json({zed.id, nullptr, nullptr}));
  list = get("/api/characters");
  CHECK_EQ(list["suggested"], Json::array());
  CHECK_EQ(pluck(list["unnamed"], "id"), Json({zed.id}));
  CHECK_EQ(post(url + "/accept-suggestion").status, 409);
  CHECK_EQ(post(url + "/dismiss-suggestion").status, 409);
}

TEST("a character's faces come best first, in pages, without rejected ones") {
  const std::string url = "/api/characters/" + S(mira.id) + "/detections";
  const Json page = get(url + "?limit=2");
  CHECK_EQ(page["total"], 3);
  CHECK_EQ(pluck(page["items"], "id"), Json({mira.detections[0], mira.detections[1]}));
  CHECK_EQ(page["items"][0]["cropUrl"], "/api/characters/crops/" + S(mira.detections[0]));
  CHECK_EQ(page["nextOffset"], 2);
  post("/api/character-detections/" + S(mira.detections[2]) + "/reject");
  const Json after = get(url);
  CHECK_EQ(Json({after["total"], pluck(after["items"], "id"), after["nextOffset"]}), Json({2, {mira.detections[0], mira.detections[1]}, nullptr}));
  CHECK_EQ(api().get("/api/characters/999999/detections").status, 404);
}

TEST("naming a face in an unnamed group names the whole group") {
  const Json named = post("/api/character-detections/" + S(zed.detections[1]) + "/name", {{"name", "Zed"}}).json();
  CHECK_EQ(Json({named["id"], named["characterId"], named["characterName"], named["assignment"]}), Json({zed.detections[1], zed.id, "zed", "auto"}));
  CHECK_EQ(linksOf("zed"), allFrom(zedMedia, "character"));
}

TEST("naming a face of a named character moves just that face, making the character when new") {
  const i64 before = characterCount().get<i64>();
  const Json moved = post("/api/character-detections/" + S(mira.detections[1]) + "/name", {{"name", "Ivo"}}).json();
  CHECK_EQ(Json({moved["characterName"], moved["assignment"]}), Json({"ivo", "user"}));
  CHECK(moved["characterId"] != mira.id);
  CHECK_EQ(characterCount(), before + 1);
  CHECK_EQ(linksOf("ivo"), allFrom({miraMedia[1]}, "character"));
  CHECK_EQ(linksOf("mira"), allFrom({miraMedia[0]}, "character"));

  // A name some character already has joins that character; a rejected face can be named too.
  const Json back = post("/api/character-detections/" + S(mira.detections[2]) + "/name", {{"name", "mira"}}).json();
  CHECK_EQ(Json({back["characterId"], back["characterName"], back["assignment"]}), Json({mira.id, "mira", "user"}));
  CHECK_EQ(linksOf("mira"), allFrom({miraMedia[0], miraMedia[2]}, "character"));
}

TEST("a face cannot be named after a general tag, and nothing is left behind") {
  const Json before = characterCount();
  CHECK_EQ(post("/api/character-detections/" + S(mira.detections[0]) + "/name", {{"name", "solo"}}).status, 409);
  CHECK_EQ(characterCount(), before);
  CHECK_EQ(characterOf(mira.detections[0]), mira.id);
}

// --- With the other sources of tags -----------------------------------------------------------------------

TEST("a character tag taken off one item by hand stays off when the character grows") {
  const std::vector<i64> media = {addPage(), addPage()};
  namedGroup("lila", 1100, media);
  CHECK_EQ(linksOf("lila"), allFrom(media, "character"));
  CHECK_EQ(api().send("PATCH", "/api/media/" + S(media[0]) + "/tags", {{"remove", {"lila"}}}).status, 200);
  const i64 later = newFace(1100, 1130);
  CHECK_EQ(linksOf("lila"), allFrom({media[1], later}, "character"));
}

TEST("merging a named character's tag into another tag moves the character onto it") {
  const std::vector<i64> media = {addPage(), addPage()};
  const Named cat = namedGroup("carrot_cat", 1200, media);
  CHECK_EQ(post("/api/tag-relations/siblings", {{"from", "carrot_cat"}, {"to", "carrot"}, {"category", "character"}}).status, 200);
  CHECK_EQ(get("/api/characters/" + S(cat.id))["name"], "carrot");
  const i64 later = newFace(1200, 1230);
  CHECK_EQ(linksOf("carrot_cat"), Json::array());
  CHECK_EQ(linksOf("carrot"), allFrom({media[0], media[1], later}, "character"));
}

TEST("merging the tags of two named characters merges the characters") {
  const std::vector<i64> annMedia = {addPage(), addPage()}, anneMedia = {addPage(), addPage()};
  const Named ann = namedGroup("ann", 1300, annMedia), anne = namedGroup("anne", 1400, anneMedia);
  CHECK_EQ(post("/api/tag-relations/siblings", {{"from", "anne"}, {"to", "ann"}}).status, 200);
  CHECK_EQ(api().get("/api/characters/" + S(anne.id)).status, 404);
  const Json merged = get("/api/characters/" + S(ann.id));
  CHECK_EQ(Json({merged["name"], merged["mediaCount"]}), Json({"ann", 4}));
  CHECK_EQ(linksOf("ann"), allFrom({annMedia[0], annMedia[1], anneMedia[0], anneMedia[1]}, "character"));
  CHECK_EQ(linksOf("anne"), Json::array());
}

TEST("a tag the AI found on its own goes back to it when the character lets go of the item") {
  const std::vector<i64> media = {addPage(), addPage()};
  tagMedia(media[0], "hatsune_miku", "character");
  const Named miku = namedGroup("hatsune_miku", 1500, media);
  CHECK_EQ(scoredLinksOf("hatsune_miku"), Json({{media[0], "character", 0.9}, {media[1], "character", nullptr}}));
  CHECK_EQ(post("/api/character-detections/" + S(miku.detections[0]) + "/reject").status, 200);
  CHECK_EQ(scoredLinksOf("hatsune_miku"), Json({{media[0], "ai", 0.9}, {media[1], "character", nullptr}}));
  post("/api/characters/" + S(miku.id) + "/name", {{"name", "miku_hatsune"}});
  CHECK_EQ(scoredLinksOf("hatsune_miku"), Json::array({Json({media[0], "ai", 0.9})}));
}

TEST("a tag the AI stopped finding goes away with the character instead") {
  const std::vector<i64> media = {addPage(), addPage()};
  {
    Locked lock;
    applyPredictedTags(media[0], {{"kasane_teto", "character", 0.8}});
  }
  const Named teto = namedGroup("kasane_teto", 1600, media);
  CHECK_EQ(scoredLinksOf("kasane_teto")[0], Json({media[0], "character", 0.8}));
  {
    Locked lock;
    applyPredictedTags(media[0], {});
  }
  CHECK_EQ(post("/api/character-detections/" + S(teto.detections[0]) + "/reject").status, 200);
  CHECK_EQ(linksOf("kasane_teto"), allFrom({media[1]}, "character"));
}
