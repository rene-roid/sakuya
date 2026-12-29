#include <algorithm>
#include <cmath>
#include <set>

#include "app/settings.hpp"
#include "lib/discoverShelves.hpp"
#include "lib/media.hpp"
#include "lib/phash.hpp"
#include "routes/routes.hpp"
#include "test.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
constexpr i64 DAY = 86'400'000;
const i64 NOW = nowMs();
using Ids = std::vector<i64>;

Api& api() {
  static Api instance({registerDiscoverRoutes, registerMediaRoutes});
  return instance;
}
Json get(const std::string& path) {
  const Reply reply = api().get(path);
  CHECK_EQ(reply.status, 200);
  return reply.json();
}
Json discover(const std::string& query = "surprise=0") { return get("/api/discover?" + query); }

struct Engaged {
  i64 liked = 0;
  std::optional<i64> likedAt = {};
  i64 viewCount = 0;
  std::optional<i64> lastViewedAt = {};
  i64 createdAt = nowMs();
  std::string hash = "";
};
Engaged likedOn(i64 at) { return {.liked = 1, .likedAt = at, .viewCount = 1, .lastViewedAt = at}; }

i64 addFile(const std::string& folder, const std::string& name, const std::vector<std::string>& tags, const Engaged& e = {}) {
  static const i64 library = sqlRun("INSERT INTO libraries (name, created_at) VALUES ('test', 1)");
  Locked lock;
  db().run("INSERT INTO media (library_id, source, path, filename, type, created_at, liked, liked_at, view_count, last_viewed_at)"
           " VALUES (?, 'upload', ?, ?, ?, ?, ?, ?, ?, ?)",
           library, folder + "/" + name, name, endsWith(name, ".mp4") ? "video" : "image", e.createdAt, e.liked, e.likedAt, e.viewCount, e.lastViewedAt);
  const i64 id = db().lastId();
  if (!e.hash.empty()) db().run("UPDATE media SET perceptual_hash = ?, " PHASH_BANDS_SET " WHERE id = ?", e.hash, phashBands(e.hash), id);
  for (const auto& tag : tags) {
    db().run("INSERT OR IGNORE INTO tags (name) VALUES (?)", tag);
    db().run("INSERT INTO media_tags (media_id, tag_id) SELECT ?, id FROM tags WHERE name = ?", id, tag);
  }
  return id;
}
/** One item per folder unless told otherwise, so the folder rule stays out of scoring tests. */
i64 add(const std::string& name, const std::vector<std::string>& tags = {}, const Engaged& e = {}, const std::string& folder = "") {
  return addFile(folder.empty() ? "/lib/" + name : folder, name + ".png", tags, e);
}
Ids addMany(int count, const std::string& name, const std::vector<std::string>& tags = {}, const Engaged& e = {}, const std::string& folder = "") {
  Ids out;
  for (int i = 1; i <= count; i++) out.push_back(add(name + std::to_string(i), tags, e, folder));
  return out;
}

void resetLibrary() {
  Locked lock;
  db().exec("DELETE FROM media_tags; DELETE FROM media; DELETE FROM tags; DELETE FROM tag_preferences; DELETE FROM media_feedback;");
  setSetting("discover_last_visit", "");
  setSetting("discover_visit_at", "");
  // Direct writes skip the API, so tell the profile cache.
  bumpTasteVersion();
}

Ids idsOf(const Json& items) {
  Ids out;
  for (const auto& item : items) out.push_back(item["id"].get<i64>());
  return out;
}
Ids feedIds(const std::string& query = "surprise=0") { return idsOf(discover("limit=200&" + query)["items"]); }
i64 indexOf(const Ids& list, i64 id) { return std::find(list.begin(), list.end(), id) - list.begin(); }
bool has(const Ids& list, i64 id) { return std::find(list.begin(), list.end(), id) != list.end(); }
Ids reversed(Ids list) {
  std::reverse(list.begin(), list.end());
  return list;
}
Ids sorted(Ids list) {
  std::sort(list.begin(), list.end());
  return list;
}
Ids first(const Ids& list, std::size_t count) { return Ids(list.begin(), list.begin() + std::ptrdiff_t(std::min(count, list.size()))); }
Ids operator+(Ids a, const Ids& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}
Json itemOf(const Json& feed, i64 id) {
  for (const auto& item : feed["items"])
    if (item["id"] == id) return item;
  return nullptr;
}
/** The value, or null for a field that isn't there. */
Json field(const Json& item, const char* key) { return item.contains(key) ? item[key] : Json(nullptr); }

int setMode(const std::string& tag, const Json& mode) { return api().send("PUT", "/api/discover/tags/" + tag, {{"mode", mode}}).status; }
int hide(i64 id, bool hidden = true) { return api().send("POST", "/api/discover/feedback", {{"mediaId", id}, {"hidden", hidden}}).status; }
int progress(i64 id, const Json& body) { return api().send("PATCH", "/api/media/" + std::to_string(id) + "/progress", body).status; }

struct AlphaBeta {
  Ids likedA, likedB;
  i64 alpha, beta;
};
/** Two tags liked alike, one unseen item each; beta's item wins the tie on id. */
AlphaBeta seedAlphaBeta() {
  resetLibrary();
  AlphaBeta s;
  s.likedA = addMany(2, "liked-a", {"alpha"}, likedOn(NOW - 1000));
  s.likedB = addMany(2, "liked-b", {"beta"}, likedOn(NOW - 1000));
  s.alpha = add("alpha", {"alpha"});
  s.beta = add("beta", {"beta"});
  return s;
}

struct Seeded {
  i64 wanted, adjacent, unrelated, seen, relatedOnly;
};
/**
 * Liked: the taste signal. "sunset" is the tag the user engages with; "beach" only ever appears next to it,
 * so it should ride along. "driftwood" is never engaged with: it reaches the profile through co-occurrence.
 */
const Seeded& seeded() {
  static const Seeded s = [] {
    Seeded out;
    const Engaged liked{.liked = 1, .likedAt = nowMs()};
    addFile("/tmp", "liked-a.png", {"sunset", "beach"}, liked);
    addFile("/tmp", "liked-b.png", {"sunset"}, liked);
    out.wanted = addFile("/tmp", "match.png", {"sunset"});
    out.adjacent = addFile("/tmp", "adjacent.png", {"beach"});
    out.unrelated = addFile("/tmp", "unrelated.png", {"spreadsheet"});
    out.seen = addFile("/tmp", "seen.png", {"sunset"}, {.viewCount = 9, .lastViewedAt = nowMs()});
    addFile("/tmp", "clip.mp4", {"sunset"});
    addFile("/tmp", "bridge-a.png", {"sunset", "driftwood"});
    addFile("/tmp", "bridge-b.png", {"sunset", "driftwood"});
    out.relatedOnly = addFile("/tmp", "driftwood-only.png", {"driftwood"});
    return out;
  }();
  return s;
}
}  // namespace

TEST("taste profile ranks matching tags first, credits the tag, and sinks already-seen media") {
  const Seeded& s = seeded();
  const Json feed = discover();
  const Ids ids = idsOf(feed["items"]);
  CHECK_EQ(feed["total"], 10);
  CHECK(indexOf(ids, s.wanted) < indexOf(ids, s.adjacent));
  CHECK_EQ(itemOf(feed, s.wanted)["reasonTag"], "sunset");
  // Co-occurrence pulls in "beach" content the user never explicitly engaged with.
  CHECK(indexOf(ids, s.adjacent) < indexOf(ids, s.unrelated));
  CHECK_EQ(itemOf(feed, s.adjacent)["reasonTag"], "beach");
  // A tag reached only through co-occurrence says so: the card shouldn't claim you engaged with it.
  CHECK_EQ(itemOf(feed, s.relatedOnly)["reasonTag"], "driftwood");
  CHECK_EQ(itemOf(feed, s.relatedOnly)["reasonRelated"], true);
  CHECK(!itemOf(feed, s.wanted).contains("reasonRelated"));
  CHECK(!itemOf(feed, s.adjacent).contains("reasonRelated"));
  // An unmatched item still shows up, and seen media is ranked lower, not dropped.
  CHECK(has(ids, s.unrelated));
  CHECK(!itemOf(feed, s.unrelated).contains("reasonTag"));
  CHECK(has(ids, s.seen) && indexOf(ids, s.seen) > indexOf(ids, s.wanted));
}

TEST("the type filter splits the feed, and surprise=1 with limit=1 is one random pick") {
  seeded();
  const Json images = discover("type=image&surprise=0");
  for (const auto& item : images["items"]) CHECK_EQ(item["type"], "image");
  CHECK_EQ(images["total"], 9);
  const Json lucky = discover("surprise=1&limit=1&seed=7");
  CHECK_EQ(lucky["items"].size(), 1);
  CHECK_EQ(discover("surprise=1&limit=1&seed=7"), lucky);
  CHECK(discover("surprise=1&limit=1&seed=4242")["items"][0]["id"] != lucky["items"][0]["id"]);
}

TEST("dwell time on an image feeds the profile like watch time does on a video") {
  const Seeded& s = seeded();
  const Ids dwelled = {addFile("/tmp", "dwelled-a.png", {"macro"}), addFile("/tmp", "dwelled-b.png", {"macro"})};
  const i64 target = addFile("/tmp", "macro-match.png", {"macro"});
  // Nothing has been dwelled on yet, so "macro" carries no taste at all.
  const Json before = discover();
  CHECK(!itemOf(before, target).contains("reasonTag"));
  CHECK(indexOf(idsOf(before["items"]), target) > indexOf(idsOf(before["items"]), s.adjacent));

  for (const i64 id : dwelled) CHECK_EQ(progress(id, {{"progress", 0}, {"dwellDelta", 200}}), 200);
  CHECK_EQ(sqlOne("SELECT dwell_seconds FROM media WHERE id = ?", dwelled[0]), 200);
  // Time spent on two macro images is enough to lift a third above content that only got there by adjacency.
  const Json after = discover();
  CHECK_EQ(itemOf(after, target)["reasonTag"], "macro");
  CHECK(indexOf(idsOf(after["items"]), target) < indexOf(idsOf(after["items"]), s.adjacent));
}

TEST("a like is reflected in the next feed rather than waiting out the profile cache") {
  const Seeded& s = seeded();
  CHECK(!itemOf(discover(), s.unrelated).contains("reasonTag"));
  CHECK_EQ(api().send("PATCH", "/api/media/" + std::to_string(s.unrelated) + "/like", {{"liked", true}}).status, 200);
  CHECK_EQ(itemOf(discover(), s.unrelated)["reasonTag"], "spreadsheet");
}

TEST("a scroll keeps its ordering when the profile changes between pages") {
  seeded();
  const Json start = discover("limit=2&surprise=0");
  Ids seen = idsOf(start["items"]);
  // Opening a first-page item marks it seen, which sinks its score. Scored again with the new profile, the
  // rest of this scroll would rank it below the cursor and serve it a second time.
  CHECK_EQ(progress(seen[0], {{"progress", 0}, {"view", true}}), 200);
  for (Json cursor = start["nextCursor"]; !cursor.is_null();) {
    const Json page = discover("limit=2&surprise=0&cursor=" + cursor.get<std::string>());
    CHECK(page["total"].is_null());
    seen = seen + idsOf(page["items"]);
    cursor = page["nextCursor"];
  }
  CHECK_EQ(std::set<i64>(seen.begin(), seen.end()).size(), seen.size());
  CHECK_EQ(seen.size(), start["total"]);
  // A fresh feed does pick up the view: the item sinks from the top.
  CHECK(discover("limit=2&surprise=0")["items"][0]["id"] != start["items"][0]["id"]);
}

// From here on each test seeds its own library, so that it can check the whole order.

TEST("five strong tags beat forty weak ones") {
  resetLibrary();
  const std::vector<std::string> strong = {"s1", "s2", "s3", "s4", "s5"};
  std::vector<std::string> weak;
  for (int i = 0; i < 40; i++) weak.push_back("w" + std::to_string(i));
  // Every strong tag is on three liked items; every weak one on a single liked item and on ten others nobody
  // engaged with, so each weak tag is worth a fifth of a strong one.
  const Ids liked = addMany(3, "liked", strong, likedOn(NOW - 1000));
  const i64 weakLiked = add("weak-liked", weak, likedOn(NOW - 1000));
  const Ids filler = addMany(10, "filler", weak);
  const i64 fiveStrong = add("five-strong", strong), fortyWeak = add("forty-weak", weak);
  // Summing every match scored fortyWeak 40 x 0.28 = 11.2 against fiveStrong's 5 x 1.4 = 7. Counting the
  // five best, fortyWeak is down to 1.4. Liked items sink as already seen.
  CHECK_EQ(feedIds(), Ids{fiveStrong} + reversed(liked) + Ids{fortyWeak} + reversed(filler) + Ids{weakLiked});
}

TEST("a fresh like outweighs an old one") {
  resetLibrary();
  const Ids rainLiked = addMany(2, "rain-liked", {"rain"}, likedOn(NOW - 1000));
  const Ids snowLiked = addMany(2, "snow-liked", {"snow"}, likedOn(NOW - 365 * DAY));
  const i64 rain = add("rain", {"rain"});
  // Added last, so with the two likes weighed alike it would win the tie on id.
  const i64 snow = add("snow", {"snow"});
  CHECK_EQ(feedIds(), Ids{rain} + reversed(rainLiked) + Ids{snow} + reversed(snowLiked));
}

TEST("a 1 s open does not count as a view, a 2 s one does") {
  resetLibrary();
  const i64 id = add("opened", {"harbour"});
  CHECK_EQ(progress(id, {{"view", true}, {"openSeconds", 1}}), 200);
  CHECK_EQ(sqlAll("SELECT view_count AS c, last_viewed_at AS at FROM media WHERE id = ?", id), Json::array({{{"c", 0}, {"at", nullptr}}}));
  // Skipped past, so "harbour" carries no taste and the item isn't sunk as seen.
  CHECK(!discover()["items"][0].contains("reasonTag"));
  progress(id, {{"view", true}, {"openSeconds", 2}});
  CHECK_EQ(sqlOne("SELECT view_count FROM media WHERE id = ?", id), 1);
  CHECK(sqlOne("SELECT last_viewed_at FROM media WHERE id = ?", id).get<i64>() >= NOW);
}

TEST("one folder never fills a window of twenty") {
  resetLibrary();
  const Ids others = addMany(60, "other");
  const Ids batch = addMany(30, "shot", {"cat"}, {}, "/lib/batch");
  const i64 liked = add("liked-cat", {"cat"}, likedOn(NOW - 1000), "/lib/liked");
  const Ids ids = feedIds();
  // Ranked alone, all thirty shots would come first. Four of them, then the liked item (a fifth "cat" card is
  // still within the reason cap), then items from other folders.
  CHECK_EQ(first(ids, 20), first(reversed(batch), 4) + Ids{liked} + first(reversed(others), 15));
  for (std::size_t i = 0; i + 20 <= 60; i++)
    CHECK(std::count_if(ids.begin() + std::ptrdiff_t(i), ids.begin() + std::ptrdiff_t(i) + 20, [&](i64 id) { return has(batch, id); }) <= 4);
  // Nothing is dropped: the rest of the batch comes later.
  CHECK_EQ(std::set<i64>(ids.begin(), ids.end()).size(), 91);
}

TEST("near-duplicates collapse to one per page, wherever they were saved") {
  resetLibrary();
  const Ids others = addMany(70, "other");
  Ids copies;
  for (int i = 0; i < 10; i++) copies.push_back(add("copy" + std::to_string(i), {"cat"}, {.hash = "ffff0000ffff00" + toHex(std::string(1, char(i * 3)))}));
  add("liked-cat", {"cat"}, likedOn(NOW - 1000));
  const Ids page = idsOf(discover("surprise=0&limit=60")["items"]);
  CHECK_EQ(page[0], copies[9]);
  Ids shown;
  for (const i64 id : page)
    if (has(copies, id)) shown.push_back(id);
  CHECK_EQ(shown, Ids{copies[9]});
  CHECK(has(page, others[69]));
}

TEST("pagination never repeats or skips an item, whatever the page size") {
  resetLibrary();
  // Three folders of batches, a reason tag shared by most, near-duplicate hashes: every rule defers something.
  for (int i = 0; i < 90; i++)
    add("item" + std::to_string(i), {i % 3 ? "cat" : "dog"}, {.hash = i % 4 ? "" : "000000000000" + toHex(std::string(1, char(i % 16))) + "00"},
        "/lib/f" + std::to_string(i % 3));
  add("liked-cat", {"cat"}, likedOn(NOW - 1000));
  add("liked-dog", {"dog"}, likedOn(NOW - 2000));
  const Ids whole = feedIds("surprise=0.3&seed=5");
  Ids walked;
  std::string cursor;
  do {
    const Json page = discover("surprise=0.3&seed=5&limit=7" + (cursor.empty() ? "" : "&cursor=" + cursor));
    walked = walked + idsOf(page["items"]);
    cursor = page["nextCursor"].is_null() ? "" : page["nextCursor"].get<std::string>();
  } while (!cursor.empty());
  CHECK_EQ(walked, whole);
  CHECK_EQ(std::set<i64>(walked.begin(), walked.end()).size(), 92);
  // A cursor from before the feed was varied is refused rather than misread as an offset.
  for (const auto& parts : {Json({0.43, 12, 1}), Json({"a", 1, 1}), Json({1}), Json({-1, 1})})
    CHECK_EQ(api().get("/api/discover?cursor=" + encodeCursor(parts)).status, 400);
  // One whose snapshot is gone goes on in the current order.
  CHECK_EQ(idsOf(discover("surprise=0.3&seed=5&limit=7&cursor=" + encodeCursor({7, 999999}))["items"]), Ids(whole.begin() + 7, whole.begin() + 14));
}

TEST("boost raises an item above an unboosted peer, and clearing it restores the order") {
  const auto s = seedAlphaBeta();
  const Ids before = Ids{s.beta, s.alpha} + reversed(s.likedB) + reversed(s.likedA);
  CHECK_EQ(feedIds(), before);
  CHECK_EQ(setMode("alpha", "boost"), 200);
  // Doubled, alpha's unseen item leads and even its already-seen ones (x0.4 of a doubled weight) sit right
  // under beta's unseen one (half the new best score).
  CHECK_EQ(feedIds(), Ids({s.alpha, s.beta}) + reversed(s.likedA) + reversed(s.likedB));
  setMode("alpha", nullptr);
  CHECK_EQ(feedIds(), before);
}

TEST("less of a tag cuts it to a quarter without hiding anything") {
  const auto s = seedAlphaBeta();
  setMode("beta", "less");
  // beta's unseen item (0.25) now ranks under alpha's already-seen ones (0.4), but stays.
  CHECK_EQ(feedIds(), Ids{s.alpha} + reversed(s.likedA) + Ids{s.beta} + reversed(s.likedB));
  const Json feed = discover();
  CHECK_EQ(feed["total"], 6);
  CHECK_EQ(feed["items"][3]["reasonTag"], "beta");
}

TEST("a muted tag removes its items from the feed and its total, and unmuting brings them back") {
  resetLibrary();
  const i64 rainLiked = add("rain-liked", {"rain"}, likedOn(NOW - 1000)), snowLiked = add("snow-liked", {"snow"}, likedOn(NOW - 1000));
  const i64 rain = add("rain", {"rain", "street"}), snow = add("snow", {"snow"}), plain = add("plain", {"street"});
  setMode("rain", "mute");
  const Json feed = discover();
  CHECK_EQ(idsOf(feed["items"]), Ids({snow, snowLiked, plain}));
  CHECK_EQ(feed["total"], 3);
  setMode("rain", nullptr);
  CHECK_EQ(sorted(feedIds()), Ids({rainLiked, snowLiked, rain, snow, plain}));
}

TEST("every taste tag muted: the profile says so and the feed falls back to random") {
  seedAlphaBeta();
  const i64 plain = add("plain");
  setMode("alpha", "mute");
  setMode("beta", "mute");
  const Json profile = get("/api/discover/profile");
  CHECK_EQ(profile["activeTags"], 0);
  Json tags = Json::array();
  for (const auto& t : profile["tags"]) tags.push_back({t["name"], t["mode"]});
  CHECK_EQ(tags, Json::parse(R"([["alpha","mute"],["beta","mute"]])"));
  const Json feed = discover();
  CHECK_EQ(idsOf(feed["items"]), Ids{plain});
  CHECK(!feed["items"][0].contains("reasonTag"));
}

TEST("hidden items never return, and undoing the hide puts them back in place") {
  const auto s = seedAlphaBeta();
  const Ids before = feedIds();
  CHECK_EQ(hide(s.beta), 200);
  CHECK_EQ(feedIds(), Ids{s.alpha} + reversed(s.likedA) + reversed(s.likedB));
  // A reshuffle or a pure-random feed doesn't bring it back either.
  CHECK(!has(feedIds("surprise=1&seed=99"), s.beta));
  CHECK_EQ(get("/api/discover/profile")["hiddenCount"], 1);
  hide(s.beta, false);
  CHECK_EQ(feedIds(), before);
  CHECK_EQ(hide(999'999), 404);
  CHECK_EQ(hide(0), 400);
  // All of them at once.
  hide(s.alpha);
  hide(s.beta);
  CHECK_EQ(api().send("DELETE", "/api/discover/feedback").json(), Json({{"cleared", 2}}));
  CHECK_EQ(feedIds(), before);
}

TEST("not interested lowers the hidden item's tags a little") {
  resetLibrary();
  // Same usage for both tags (three items each), so only the hide tells them apart.
  addMany(2, "liked-cat", {"cat"}, likedOn(NOW - 1000));
  addMany(2, "liked-dog", {"dog"}, likedOn(NOW - 1000));
  const i64 cat = add("cat", {"cat"});
  add("dog", {"dog"});
  const auto weights = [] {
    Json out = Json::object();
    const Json profile = get("/api/discover/profile");
    for (const auto& t : profile["tags"]) out[t["name"].get<std::string>()] = t["weight"];
    return out;
  };
  CHECK_EQ(weights(), Json({{"cat", 1}, {"dog", 1}}));
  hide(cat);
  // Two likes with one view each are 2 x 5.6 = 11.2; the hide takes 1.5 of that.
  const Json after = weights();
  CHECK_EQ(after["dog"], 1);
  CHECK(std::fabs(after["cat"].get<double>() - 9.7 / 11.2) < 1e-6);
}

TEST("the taste panel lists display names, neighbours and preferences") {
  resetLibrary();
  add("liked1", {"hatsune_miku", "stage"}, likedOn(NOW - 1000));
  add("liked2", {"hatsune_miku"}, likedOn(NOW - 1000));
  addMany(2, "bridge", {"hatsune_miku", "microphone"});
  sqlRun("UPDATE tags SET category = 'character', display_name = 'Miku' WHERE name = 'hatsune_miku'");
  setMode("stage", "less");
  setMode("long_gone", "boost");
  Json profile = get("/api/discover/profile");
  CHECK_EQ(profile["activeTags"], 2);
  for (auto& t : profile["tags"]) t["weight"] = std::round(t["weight"].get<double>() * 1000) / 1000;
  // Bars show engagement before preferences: stage's one like, 5.6 / (1 + 8), against miku's 11.2 / (4 + 8).
  // A neighbour enters at 0.35 of the weakest seed, which is stage after "less" cut it to a quarter:
  // 0.622 x 0.25 x 0.35 / 0.933. A preference on a tag no item carries any more can still be taken back.
  CHECK_EQ(profile["tags"], Json::parse(R"([
    {"name":"hatsune_miku","category":"character","displayName":"Miku","weight":1.0,"related":false,"mode":null},
    {"name":"stage","category":"general","displayName":null,"weight":0.667,"related":false,"mode":"less"},
    {"name":"microphone","category":"general","displayName":null,"weight":0.058,"related":true,"mode":null},
    {"name":"long_gone","category":"general","displayName":null,"weight":0.0,"related":false,"mode":"boost"}])"));
  CHECK_EQ(setMode("stage", "loud"), 400);
  CHECK_EQ(api().send("PUT", "/api/discover/tags/stage", Json::object()).status, 400);
}

// --- Shelves ----------------------------------------------------------------------------------------------

namespace {
i64 daysAgo(i64 n) { return NOW - n * DAY; }
struct Shelves {
  Ids fox, bridge, owl, forest, heronOld, fresh;
};
Shelves seedShelves() {
  resetLibrary();
  const i64 old = daysAgo(10);
  const auto engaged = [&](i64 likedAt, i64 views, i64 viewedAt) {
    return Engaged{.liked = 1, .likedAt = likedAt, .viewCount = views, .lastViewedAt = viewedAt, .createdAt = old};
  };
  Shelves s;
  addMany(5, "fox-liked", {"fox"}, engaged(NOW - 1000, 1, NOW - 1000));
  addMany(3, "owl-liked", {"owl"}, engaged(NOW - 1000, 1, NOW - 1000));
  s.fox = addMany(4, "fox", {"fox"}, {.createdAt = old});
  // "forest" only ever travels with fox, so it is a neighbour, never your own taste.
  s.bridge = addMany(2, "bridge", {"fox", "forest"}, {.createdAt = old});
  s.owl = addMany(3, "owl", {"owl"}, {.createdAt = old});
  s.forest = addMany(3, "forest", {"forest"}, {.createdAt = old});
  s.heronOld = addMany(3, "heron-old", {"heron"}, engaged(daysAgo(90), 1, daysAgo(90)));
  add("heron-opened", {"heron"}, engaged(daysAgo(90), 2, daysAgo(10)));
  add("heron-recent", {"heron"}, engaged(daysAgo(20), 1, daysAgo(20)));
  s.fresh = addMany(3, "new", {"plain"}, {.createdAt = NOW - 1000});
  Locked lock;
  setSetting("discover_last_visit", std::to_string(daysAgo(5)));
  return s;
}
Json shelves(const std::string& query = "surprise=0") { return get("/api/discover/shelves?" + query)["shelves"]; }
Json shelfIds(const Json& list) {
  Json out = Json::object();
  for (const auto& s : list) out[s["id"].get<std::string>()] = idsOf(s["items"]);
  return out;
}
}  // namespace

TEST("each shelf holds exactly what its title says, and empty shelves are left off") {
  const auto s = seedShelves();
  const Json list = shelves();
  Json titles = Json::array();
  for (const auto& shelf : list) titles.push_back({shelf["id"], shelf["title"]});
  // heron is the third taste tag, but every heron item is already liked: no shelf.
  CHECK_EQ(titles, Json::parse(R"([["like:fox","Because you like fox"],["like:owl","Because you like owl"],
    ["new","New since your last visit"],["rediscover","Rediscover"],["offbeat","Off the beaten path"]])"));
  CHECK_EQ(shelfIds(list), Json({// Unseen only. The bridges carry fox and forest, so they score above fox alone.
                                 {"like:fox", reversed(s.bridge) + reversed(s.fox)},
                                 {"like:owl", reversed(s.owl)},
                                 {"new", reversed(s.fresh)},
                                 // Liked over 60 days ago and not opened for 30.
                                 {"rediscover", reversed(s.heronOld)},
                                 // The best match is a neighbour tag, not one you engaged with.
                                 {"offbeat", reversed(s.forest)}}));
  CHECK_EQ(list[0]["tag"], "fox");
  CHECK(!list[2].contains("tag"));
  CHECK_EQ(list[4]["items"][0]["reasonTag"], "forest");
  CHECK_EQ(list[4]["items"][0]["reasonRelated"], true);
}

TEST("see all is the feed narrowed to the shelf, paged and counted") {
  const auto s = seedShelves();
  const Json start = discover("shelf=like:fox&surprise=0&limit=4");
  CHECK_EQ(start["total"], 6);
  CHECK_EQ(idsOf(start["items"]), reversed(s.bridge) + first(reversed(s.fox), 2));
  const Json next = discover("shelf=like:fox&surprise=0&limit=4&cursor=" + start["nextCursor"].get<std::string>());
  CHECK_EQ(idsOf(next["items"]), Ids({s.fox[1], s.fox[0]}));
  CHECK(next["nextCursor"].is_null());
  CHECK_EQ(sorted(feedIds("surprise=0&shelf=rediscover")), s.heronOld);
  CHECK_EQ(api().get("/api/discover?shelf=nonsense").status, 404);
  CHECK_EQ(api().get("/api/discover?shelf=like:no_such_tag").json(), Json({{"error", "Shelf not found"}}));
}

TEST("muting the top tag hands its shelf to the next tag and empties everything it carried") {
  const auto s = seedShelves();
  setMode("fox", "mute");
  const Json list = shelves();
  Json names = Json::array();
  Ids shown;
  for (const auto& shelf : list) names.push_back(shelf["id"]), shown = shown + idsOf(shelf["items"]);
  // forest was only a neighbour of fox, so off the beaten path goes with it.
  CHECK_EQ(names, Json({"like:owl", "new", "rediscover"}));
  for (const i64 id : s.fox + s.bridge) CHECK(!has(shown, id));
}

TEST("a cold start shows only the shelves that need no taste") {
  resetLibrary();
  const Ids fresh = addMany(3, "new", {"plain"}, {.createdAt = NOW - 1000});
  {
    Locked lock;
    setSetting("discover_last_visit", std::to_string(daysAgo(1)));
  }
  CHECK_EQ(shelfIds(shelves()), Json({{"new", reversed(fresh)}}));
}

TEST("the last visit moves only after a break, not on every page open") {
  resetLibrary();
  const auto setting = [](const char* key) {
    Locked lock;
    return getSetting(key);
  };
  // First ever visit: nothing to compare against yet, so no "new" shelf.
  shelves("visit=1");
  CHECK_EQ(setting("discover_last_visit"), "");
  CHECK(*parseDigits(setting("discover_visit_at")) >= NOW);
  // A reload a moment later is the same visit.
  shelves("visit=1");
  CHECK_EQ(setting("discover_last_visit"), "");
  // Back after an hour: the previous visit is what "new" is measured from, already in this answer.
  {
    Locked lock;
    setSetting("discover_visit_at", std::to_string(NOW - 3'600'000));
  }
  const Ids added = addMany(3, "since", {"plain"}, {.createdAt = NOW - 1000});
  CHECK_EQ(shelfIds(shelves("visit=1"))["new"], reversed(added));
  CHECK_EQ(setting("discover_last_visit"), std::to_string(NOW - 3'600'000));
}

TEST("a shelf names its tag the way the web app does") {
  CHECK_EQ(tagLabelText("long_hair", "general", {}), "long hair");
  CHECK_EQ(tagLabelText("asuna_(sao)", "character", {}), "Asuna (sao)");
  CHECK_EQ(tagLabelText("sword_art_online", "copyright", {}), "Sword Art Online");
  CHECK_EQ(tagLabelText("^_^", "general", {}), "^_^");
  CHECK_EQ(tagLabelText("sensitive", "rating", {}), "Sensitive");
  CHECK_EQ(tagLabelText("asuna_(sao)", "character", " Asuna! "), "Asuna!");
  CHECK_EQ(tagLabelText("élan_vital", "artist", {}), "Élan Vital");
}

// --- More like this -----------------------------------------------------------------------------------------

namespace {
struct Like {
  i64 source, both, rainOnly, umbrellaOnly, umbrella2;
  Ids outdoors;
  i64 ratingOnly, untagged;
};
Like seedLike() {
  resetLibrary();
  Like s;
  s.source = add("source", {"rain", "umbrella", "outdoors", "general"});
  s.both = add("both", {"rain", "umbrella"});
  s.rainOnly = add("rain-only", {"rain"});
  s.umbrellaOnly = add("umbrella-only", {"umbrella"});
  s.umbrella2 = add("umbrella2", {"umbrella"});
  s.outdoors = addMany(5, "outdoors", {"outdoors"});
  s.ratingOnly = add("rating-only", {"general"});
  s.untagged = add("untagged");
  sqlRun("UPDATE tags SET category = 'rating' WHERE name = 'general'");
  return s;
}
Json like(i64 id, const std::string& query = "") { return get("/api/discover/like/" + std::to_string(id) + query); }
Ids likeIds(i64 id, const std::string& query = "") { return idsOf(like(id, query)["items"]); }
}  // namespace

TEST("a rare shared tag outranks a common one, and sharing two beats sharing one") {
  const auto s = seedLike();
  // 12 items: rain is on 3 (ln 4 = 1.39), umbrella on 4 (ln 3 = 1.10), outdoors on 6 (ln 2 = 0.69).
  const Json res = like(s.source);
  CHECK_EQ(res["source"]["id"], s.source);
  CHECK_EQ(res["ranking"], "tags");
  CHECK_EQ(idsOf(res["items"]), Ids({s.both, s.rainOnly, s.umbrella2, s.umbrellaOnly}) + reversed(s.outdoors));
  // The card credits the rarest tag each item shares.
  Json reasons = Json::array();
  for (const auto& item : res["items"]) reasons.push_back(field(item, "reasonTag"));
  CHECK_EQ(reasons, Json({"rain", "rain", "umbrella", "umbrella", "outdoors", "outdoors", "outdoors", "outdoors", "outdoors"}));
}

TEST("more like this leaves out hidden items and muted tags") {
  const auto s = seedLike();
  hide(s.both);
  setMode("outdoors", "mute");
  CHECK_EQ(likeIds(s.source), Ids({s.rainOnly, s.umbrella2, s.umbrellaOnly}));
}

TEST("on a larger library the distinctive-tag shortcut ranks the same as the full walk") {
  resetLibrary();
  // 100 "solo" fillers make solo common (idf 0.10); the two rare tags are distinctive.
  const Ids fillers = addMany(100, "filler", {"solo"});
  const i64 source = add("source", {"rare_a", "rare_b", "solo"}), both = add("both", {"rare_a", "rare_b"});
  const i64 aSolo = add("a-solo", {"rare_a", "solo"}), bSolo = add("b-solo", {"rare_b", "solo"});
  const i64 b = add("b", {"rare_b"}), a = add("a", {"rare_a"});
  // Equal idf for the two rare tags, so ties go to the newer item.
  const Ids top = {both, bSolo, aSolo, a, b};
  // limit 3: settled from the rare tags alone.
  CHECK_EQ(likeIds(source, "?limit=3"), first(top, 3));
  // limit 60: fewer than 60 share a rare tag, so the solo-only fillers fill the rest.
  CHECK_EQ(likeIds(source, "?limit=60"), top + first(reversed(fillers), 55));
}

TEST("an untagged or rating-only item has nothing to match, and a missing one is a 404") {
  const auto s = seedLike();
  CHECK_EQ(likeIds(s.untagged), Json::array());
  CHECK_EQ(likeIds(s.ratingOnly), Json::array());
  CHECK_EQ(api().get("/api/discover/like/999999").json(), Json({{"error", "Media not found"}}));
  CHECK_EQ(api().get("/api/discover/like/abc").status, 400);
  CHECK_EQ(api().get("/api/discover/like/1?limit=0").status, 400);
}
