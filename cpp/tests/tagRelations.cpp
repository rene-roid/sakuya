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
