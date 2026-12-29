#include "services/tags.hpp"
#include "test.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
i64 addMedia(const std::string& name) {
  static const i64 library = sqlRun("INSERT INTO libraries (name, created_at) VALUES ('t', 1)");
  return sqlRun("INSERT INTO media (library_id, source, path, filename, type, size_bytes, created_at) VALUES (?, 'folder', ?, ?, 'image', 1, 1)",
                library, "/x/" + name, name);
}
/** name:source of every tag on the item, by name. */
Json tagsOf(i64 media) {
  Json out = Json::array();
  for (const auto& row : sqlAll("SELECT t.name || ':' || mt.source AS v FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = ? ORDER BY t.name", media))
    out.push_back(row["v"]);
  return out;
}
void link(i64 media, const std::string& name, TagSource source, std::optional<double> confidence = {}) {
  Locked lock;
  linkTag(media, upsertTag(name, "general"), source, confidence);
  recomputeImplied({media});
}
}  // namespace

TEST("an implication adds its tag to media that have the first one, through a chain") {
  const i64 m = addMedia("a.png");
  link(m, "kitten", TagSource::User);
  Locked lock;
  recomputeImplied(addImplication("kitten", "cat", "general").mediaIds);
  recomputeImplied(addImplication("cat", "animal", "general").mediaIds);
  CHECK_EQ(tagsOf(m), Json({"animal:implied", "cat:implied", "kitten:user"}));
  CHECK_THROWS(addImplication("animal", "kitten", "general"), "would loop");
}

TEST("taking off an implied tag by hand keeps it off, and removing the implication clears the rest") {
  const i64 m = addMedia("b.png");
  link(m, "kitten", TagSource::User);
  Locked lock;
  unlinkTag(m, *findTag("animal"));
  recomputeImplied({m});
  CHECK_EQ(tagsOf(m), Json({"cat:implied", "kitten:user"}));
  const auto change = removeImplication("kitten", "cat");
  recomputeImplied(change.mediaIds, change.force);
  CHECK_EQ(tagsOf(m), Json({"kitten:user"}));
}

TEST("a merge moves links to the target and keeps the stronger one") {
  const i64 both = addMedia("c.png"), one = addMedia("d.png");
  link(both, "sun hat", TagSource::User);
  link(both, "straw hat", TagSource::Ai, 0.5);
  link(one, "sun hat", TagSource::Ai, 0.7);
  Locked lock;
  addSibling("sun hat", "straw hat", "general");
  CHECK_EQ(tagsOf(both), Json({"straw hat:user"}));
  CHECK_EQ(tagsOf(one), Json({"straw hat:ai"}));
  CHECK_EQ(upsertTag("sun hat", "general"), *findTag("straw hat"));
  CHECK_EQ(canonicalTagNames({"sun hat", "straw hat", "x"}), Json({"straw hat", "x"}));
  CHECK_THROWS(addSibling("straw hat", "sun hat", "general"), "already merged");
  removeSibling("sun hat");
  CHECK(upsertTag("sun hat", "general") != *findTag("straw hat"));
}

TEST("a sidecar's tag the AI also found goes back to the AI, not away") {
  const i64 m = addMedia("e.png");
  link(m, "sky", TagSource::Ai, 0.4);
  link(m, "sky", TagSource::Meta);
  link(m, "sea", TagSource::Meta);
  CHECK_EQ(tagsOf(m), Json({"sea:meta", "sky:meta"}));
  Locked lock;
  CHECK_EQ(releaseLinks(TagSource::Meta, "media_id = ?", {m}).size(), 2);
  CHECK_EQ(tagsOf(m), Json({"sky:ai"}));
}

TEST("the search index is right after rewriting an item's links") {
  const i64 m = addMedia("f.png");
  Locked lock;
  rewritingLinks(m, [&] { linkTag(m, upsertTag("umbrella", "general"), TagSource::User); });
  CHECK_EQ(db().ids("SELECT rowid FROM media_fts WHERE media_fts MATCH 'umbrella'"), Json({m}));
}

// --- Over HTTP --------------------------------------------------------------------------------------------

#include "routes/routes.hpp"

namespace {
Api& api() {
  static Api a({registerMediaRoutes, registerTagRoutes});
  return a;
}
Reply relate(const std::string& kind, const Json& body) { return api().send("POST", "/api/tag-relations/" + kind, body); }
}  // namespace

TEST("the old name of a merged tag finds, suggests and applies the new one") {
  const i64 a = addMedia("h1.png"), b = addMedia("h2.png");
  link(a, "uraraka", TagSource::User);
  link(b, "uraraka", TagSource::Ai, 0.9);
  const Json res = relate("siblings", {{"from", "Uraraka"}, {"to", "uraraka_ochako"}, {"category", "character"}}).json();
  CHECK_EQ(res["job"], nullptr);
  CHECK_EQ(res["siblings"][0]["to"]["name"], "uraraka_ochako");
  CHECK_EQ(api().get("/api/media/ids?tags=uraraka&sort=name").json()["ids"], Json({a, b}));
  CHECK_EQ(api().get("/api/media/ids?q=uraraka&sort=name").json()["ids"], Json({a, b}));
  const Json tags = api().get("/api/tags?q=uraraka").json();
  CHECK_EQ(tags.size(), 1);
  CHECK_EQ(Json({tags[0]["name"], tags[0]["count"]}), Json({"uraraka_ochako", 2}));
  const i64 c = addMedia("h3.png");
  api().send("PATCH", "/api/media/" + std::to_string(c) + "/tags", {{"add", {"uraraka"}}});
  CHECK_EQ(tagsOf(c), Json({"uraraka_ochako:user"}));
  CHECK_EQ(relate("siblings", {{"from", "uraraka_ochako"}, {"to", "uraraka"}}).status, 400);
  CHECK_EQ(relate("siblings", {{"from", "uraraka"}, {"to", "other"}}).status, 409);
}

TEST("a merge that would make implications loop is refused and changes nothing") {
  CHECK_EQ(relate("implications", {{"tag", "uraraka"}, {"implies", "academia"}, {"category", "copyright"}}).status, 200);
  CHECK_EQ(relate("implications", {{"tag", "academia"}, {"implies", "jump"}}).status, 200);
  const Json before = api().get("/api/tag-relations").json();
  const auto merge = relate("siblings", {{"from", "jump"}, {"to", "uraraka_ochako"}});
  CHECK_EQ(merge.status, 400);
  CHECK_EQ(merge.json()["error"], "Merging \"jump\" into \"uraraka_ochako\" would make their implications loop");
  CHECK_EQ(relate("implications", {{"tag", "uraraka"}, {"implies", "uraraka_ochako"}}).json()["error"], "A tag cannot imply itself");
  CHECK_EQ(api().get("/api/tag-relations").json(), before);
}

TEST("removing an implication over HTTP takes only what it added") {
  const i64 m = addMedia("h4.png");
  const std::string tags = "/api/media/" + std::to_string(m) + "/tags";
  api().send("PATCH", tags, {{"add", {"uraraka"}}});
  CHECK_EQ(tagsOf(m), Json({"academia:implied", "jump:implied", "uraraka_ochako:user"}));
  api().send("PATCH", tags, {{"add", {"academia"}}});
  const std::string url = "/api/tag-relations/implications/uraraka_ochako/academia";
  CHECK_EQ(api().send("DELETE", url).status, 200);
  CHECK_EQ(tagsOf(m), Json({"academia:user", "jump:implied", "uraraka_ochako:user"}));
  CHECK_EQ(api().send("DELETE", url).status, 404);
}

TEST("a merge carries the Discover preference and the label over") {
  const i64 m = addMedia("h5.png");
  api().send("PATCH", "/api/media/" + std::to_string(m) + "/tags", {{"add", {"muted_alias", "plain_target"}}});
  sqlRun("INSERT INTO tag_preferences (tag, mode, updated_at) VALUES ('muted_alias', 'mute', 0)");
  api().send("PATCH", "/api/tags/muted_alias", {{"displayName", "Nice label"}});
  relate("siblings", {{"from", "muted_alias"}, {"to", "plain_target"}});
  CHECK_EQ(sqlOne("SELECT group_concat(tag) FROM tag_preferences"), "plain_target");
  CHECK_EQ(sqlOne("SELECT display_name FROM tags WHERE name = 'plain_target'"), "Nice label");
  CHECK_EQ(sqlOne("SELECT display_name FROM tags WHERE name = 'muted_alias'"), nullptr);
}

TEST("many items are settled by a job") {
  {
    Locked lock;
    const i64 tag = ensureTag("crowd", "general");
    db().transaction([&] {
      for (int i = 0; i < 5001; i++) linkTag(addMedia("crowd-" + std::to_string(i) + ".png"), tag, TagSource::Ai, 0.5);
    });
  }
  const Json job = relate("implications", {{"tag", "crowd"}, {"implies", "many_people"}}).json()["job"];
  CHECK_EQ(job["type"], "tag-relations");
  CHECK_EQ(waitForJob(job["id"].get<i64>())["log"], "Completed. 5001 items updated.");
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE name = 'many_people'"), 5001);
}
