#include "services/tags.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "app/database.hpp"
#include "lib/media.hpp"

namespace sakuya {
namespace {

/**
 * How firmly each source holds a link; where two meet on one pair the higher one stays. A sidecar or a
 * named character outranks the AI, so a retag can't drop what the site or the user's naming said, and
 * anything outranks an implication, so the tag survives the implication going away.
 */
struct Source {
  const char* name;
  int rank;
};
constexpr Source SOURCES[] = {{"user", 3}, {"meta", 2}, {"character", 2}, {"ai", 1}, {"implied", 0}};

std::string rankOf(const std::string& column) {
  std::string sql = "CASE " + column;
  for (const auto& s : SOURCES) sql += std::string(" WHEN '") + s.name + "' THEN " + std::to_string(s.rank);
  return sql + " END";
}

std::string notVetoed(const std::string& media, const std::string& tag) {
  return "NOT EXISTS (SELECT 1 FROM media_tag_vetoes v WHERE v.media_id = " + media + " AND v.tag_id = " + tag + ")";
}

/**
 * What every statement that writes links ends with. `wins` says whether the new link takes the pair over. A
 * sidecar or character link keeps the AI's score, refreshed by each retag, so a tag the AI found on its own
 * goes back to the AI, not away, when that link is released.
 */
std::string upsert(const std::string& wins) {
  return " ON CONFLICT (media_id, tag_id) DO UPDATE SET"
         " source = CASE WHEN " + wins + " THEN excluded.source ELSE media_tags.source END,"
         " confidence = CASE WHEN NOT (" + wins + ") THEN excluded.confidence"
         "  WHEN excluded.source IN ('meta', 'character') THEN COALESCE(excluded.confidence, media_tags.confidence)"
         "  ELSE excluded.confidence END"
         " WHERE (" + wins + ") OR (media_tags.source IN ('meta', 'character') AND excluded.source = 'ai')";
}

std::string linkSql(TagSource source) {
  const Source& mine = SOURCES[int(source)];
  // A user add takes over only an implication: an AI, sidecar or character link stays what it is, so
  // removing the tag later still vetoes the one that put it there.
  std::vector<std::string> over;
  for (const auto& s : SOURCES)
    if (s.rank < mine.rank && (source != TagSource::User || std::string_view(s.name) == "implied")) over.push_back("'" + std::string(s.name) + "'");
  return "INSERT INTO media_tags (media_id, tag_id, confidence, source) SELECT ?1, ?2, ?3, '" + std::string(mine.name) + "' WHERE " +
         (source == TagSource::User ? "true" : notVetoed("?1", "?2")) +
         upsert(over.empty() ? "false" : "media_tags.source IN (" + join(over, ",") + ")");
}

// Both tables are tiny and only change through this file, so whether either has any rows is kept here and
// every tag write skips the lookups while the user has no relations at all.
bool siblingsExist = false;
bool implicationsExist = false;
void refreshFlags() {
  siblingsExist = db().getInt("SELECT 1 FROM tag_siblings LIMIT 1").has_value();
  implicationsExist = db().getInt("SELECT 1 FROM tag_implications LIMIT 1").has_value();
}

std::optional<i64> siblingTarget(i64 tagId) { return db().getInt("SELECT to_tag_id FROM tag_siblings WHERE from_tag_id = ?", tagId); }
std::string tagName(i64 id) { return db().getText("SELECT name FROM tags WHERE id = ?", id).value_or(""); }

std::vector<i64> unique(std::vector<i64> ids) {
  std::unordered_set<i64> seen;
  std::erase_if(ids, [&](i64 id) { return !seen.insert(id).second; });
  return ids;
}

void recomputeChunk(const std::vector<i64>& part, std::unordered_set<i64>& touched) {
  const std::string in = placeholders(part.size());
  db().run("DELETE FROM implied_closure");
  // Seeded from the item's own tags only, so an implied tag can never keep itself alive. UNION and not
  // UNION ALL also stops the walk on a loop, though addImplication refuses those.
  db().run("WITH RECURSIVE closure(media_id, tag_id) AS ("
           " SELECT mt.media_id, i.implies_tag_id FROM media_tags mt JOIN tag_implications i ON i.tag_id = mt.tag_id"
           " WHERE mt.media_id IN (" + in + ") AND mt.source != 'implied'"
           " UNION SELECT c.media_id, i.implies_tag_id FROM closure c JOIN tag_implications i ON i.tag_id = c.tag_id)"
           " INSERT INTO implied_closure (media_id, tag_id) SELECT media_id, tag_id FROM closure WHERE " +
               notVetoed("closure.media_id", "closure.tag_id"),
           part);
  for (auto c = db().query("DELETE FROM media_tags WHERE source = 'implied' AND media_id IN (" + in + ")"
                           " AND NOT EXISTS (SELECT 1 FROM implied_closure c WHERE c.media_id = media_tags.media_id"
                           " AND c.tag_id = media_tags.tag_id) RETURNING tag_id", part);
       c.next();)
    touched.insert(c.i(0));
  // `WHERE true` is SQLite's way to let an INSERT … SELECT carry an ON CONFLICT clause.
  for (auto c = db().query("INSERT INTO media_tags (media_id, tag_id, confidence, source)"
                           " SELECT media_id, tag_id, NULL, 'implied' FROM implied_closure WHERE true ON CONFLICT DO NOTHING RETURNING tag_id");
       c.next();)
    touched.insert(c.i(0));
}

/** Every media item whose implied tags can change when implications from `tagId` do. */
std::vector<i64> mediaAffectedBy(i64 tagId) {
  // The tag and every one that implies it, directly or through a chain.
  return db().ids(
      "WITH RECURSIVE up(id) AS (SELECT ? UNION SELECT i.tag_id FROM tag_implications i JOIN up ON i.implies_tag_id = up.id)"
      " SELECT DISTINCT media_id FROM media_tags WHERE tag_id IN (SELECT id FROM up)",
      tagId);
}

bool implies(i64 from, i64 to) {
  return db().getInt(
                 "WITH RECURSIVE down(id) AS (SELECT ? UNION SELECT i.implies_tag_id FROM tag_implications i JOIN down ON i.tag_id = down.id)"
                 " SELECT 1 FROM down WHERE id = ? LIMIT 1",
                 from, to)
      .has_value();
}

bool hasImplicationLoop() {
  std::unordered_map<i64, std::vector<i64>> next;
  for (auto c = db().query("SELECT tag_id, implies_tag_id FROM tag_implications"); c.next();) next[c.i(0)].push_back(c.i(1));
  enum State { New, Open, Done };
  std::unordered_map<i64, State> state;
  std::function<bool(i64)> visit = [&](i64 node) {
    if (state[node] != New) return state[node] == Open;
    state[node] = Open;
    if (const auto it = next.find(node); it != next.end())
      for (const i64 n : it->second)
        if (visit(n)) return true;
    state[node] = Done;
    return false;
  };
  for (const auto& [node, _] : next)
    if (visit(node)) return true;
  return false;
}

i64 linksVersion = 0;
i64 changedAt = 0;

/** A character named after the merged tag moves to the target, or into the target's character. */
void moveCharacters(i64 from, i64 to) {
  const auto into = db().getInt("SELECT id FROM characters WHERE tag_id = ?", to);
  if (!into) {
    db().run("UPDATE characters SET tag_id = ? WHERE tag_id = ?", to, from);
    return;
  }
  std::vector<std::pair<i64, std::optional<i64>>> merged;
  for (auto c = db().query("SELECT id, cover_detection_id FROM characters WHERE tag_id = ?", from); c.next();) merged.emplace_back(c.i(0), c.oi(1));
  for (const auto& [id, cover] : merged) {
    db().run("UPDATE character_detections SET character_id = ? WHERE character_id = ?", *into, id);
    db().run("UPDATE characters SET cover_detection_id = COALESCE(cover_detection_id, ?) WHERE id = ?", cover, *into);
    db().run("DELETE FROM characters WHERE id = ?", id);
  }
}

}  // namespace

const char* sourceName(TagSource source) { return SOURCES[int(source)].name; }

void initTags() {
  // One row per (media, tag) the implications reach, rebuilt for each chunk of media.
  db().exec(
      "CREATE TEMP TABLE IF NOT EXISTS implied_closure (media_id INTEGER NOT NULL, tag_id INTEGER NOT NULL,"
      " PRIMARY KEY (media_id, tag_id)) WITHOUT ROWID");
  refreshFlags();
}

std::optional<i64> findTag(const std::string& name) { return db().getInt("SELECT id FROM tags WHERE name = ?", name); }

i64 ensureTag(const std::string& name, const std::string& category) {
  if (const auto id = findTag(name)) return *id;
  db().run("INSERT INTO tags (name, category) VALUES (?, ?)", name, category);
  return db().lastId();
}
i64 upsertTag(const std::string& name, const std::string& category) { return resolveSibling(ensureTag(name, category)); }
i64 resolveSibling(i64 tagId) { return siblingsExist ? siblingTarget(tagId).value_or(tagId) : tagId; }

std::optional<std::string> siblingTargetName(const std::string& name) {
  if (!siblingsExist) return std::nullopt;
  return db().getText(
      "SELECT t.name FROM tag_siblings s JOIN tags a ON a.id = s.from_tag_id JOIN tags t ON t.id = s.to_tag_id WHERE a.name = ?", name);
}

std::vector<std::string> canonicalTagNames(const std::vector<std::string>& names) {
  std::vector<std::string> out;
  std::unordered_set<std::string> seen;
  for (const auto& name : names) {
    std::string target = siblingTargetName(name).value_or(name);
    if (seen.insert(target).second) out.push_back(std::move(target));
  }
  return out;
}

void linkTag(i64 mediaId, i64 tagId, TagSource source, std::optional<double> confidence) {
  static const std::vector<std::string> SQL = {linkSql(TagSource::User), linkSql(TagSource::Meta), linkSql(TagSource::Character),
                                               linkSql(TagSource::Ai), linkSql(TagSource::Implied)};
  db().run(SQL[int(source)], mediaId, tagId, confidence);
}

void unlinkTag(i64 mediaId, i64 tagId) {
  std::optional<std::string> source;
  {
    // To the end: the row is only gone once the statement is.
    auto c = db().query("DELETE FROM media_tags WHERE media_id = ? AND tag_id = ? RETURNING source", mediaId, tagId);
    while (c.next()) source = c.s(0);
  }
  if (source && (*source != "user" || impliedOn(mediaId, tagId)))
    db().run("INSERT INTO media_tag_vetoes (media_id, tag_id, created_at) VALUES (?, ?, ?) ON CONFLICT DO NOTHING", mediaId, tagId, nowMs());
}

void clearVeto(i64 mediaId, i64 tagId) { db().run("DELETE FROM media_tag_vetoes WHERE media_id = ? AND tag_id = ?", mediaId, tagId); }

std::vector<std::pair<i64, i64>> releaseLinks(TagSource source, const std::string& where, const std::vector<i64>& params) {
  const std::string from = std::string("source = '") + sourceName(source) + "'";
  std::vector<std::pair<i64, i64>> out;
  for (const auto& sql : {"UPDATE media_tags SET source = 'ai' WHERE " + from + " AND confidence IS NOT NULL AND (" + where + ")",
                          "DELETE FROM media_tags WHERE " + from + " AND (" + where + ")"})
    for (auto c = db().query(sql + " RETURNING media_id, tag_id", params); c.next();) out.emplace_back(c.i(0), c.i(1));
  return out;
}

void rewritingLinks(i64 mediaId, const std::function<void()>& write) {
  // With the row out of the way the triggers match nothing; it goes back in the form they produce.
  static const std::string PUT_BACK =
      "INSERT INTO media_fts (rowid, path, tags) SELECT m.id, " + searchPathSql("m") +
      ", COALESCE((SELECT group_concat(t.name, ' ') FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = m.id), '')"
      " FROM media m WHERE m.id = ?";
  db().transaction([&] {
    db().run("DELETE FROM media_fts WHERE rowid = ?", mediaId);
    write();
    db().run(PUT_BACK, mediaId);
  });
}

void recountTags(const std::vector<i64>& tagIds) {
  for (const auto& part : chunked(tagIds, ID_CHUNK))
    db().run("UPDATE tags SET usage_count = (SELECT COUNT(*) FROM media_tags WHERE media_tags.tag_id = tags.id) WHERE id IN (" +
                 placeholders(part.size()) + ")",
             part);
}
void noteLinksChanged() {
  changedAt = nowMs();
  linksVersion++;
  bumpTasteVersion();
}
void refreshUsageCounts(const std::vector<i64>& tagIds) {
  if (tagIds.empty()) return;
  recountTags(unique(tagIds));
  noteLinksChanged();
}
i64 linksChangedAt() { return changedAt; }
i64 tagLinksVersion() { return linksVersion; }

std::vector<i64> recomputeImplied(const std::vector<i64>& mediaIds, bool force) {
  if (!implicationsExist && !force) return {};
  std::unordered_set<i64> touched;
  db().transaction([&] {
    for (const auto& part : chunked(unique(mediaIds), ID_CHUNK)) recomputeChunk(part, touched);
  });
  return {touched.begin(), touched.end()};
}

bool impliedOn(i64 mediaId, i64 tagId) {
  return implicationsExist &&
         db().getInt(
                 "WITH RECURSIVE closure(tag_id) AS ("
                 " SELECT i.implies_tag_id FROM media_tags mt JOIN tag_implications i ON i.tag_id = mt.tag_id"
                 " WHERE mt.media_id = ? AND mt.source != 'implied'"
                 " UNION SELECT i.implies_tag_id FROM closure c JOIN tag_implications i ON i.tag_id = c.tag_id)"
                 " SELECT 1 FROM closure WHERE tag_id = ? LIMIT 1",
                 mediaId, tagId)
             .has_value();
}

/*
 * In one transaction every link, veto and implication on the merged tag moves to the target, and tags
 * merged into it before are pointed at the target too, so a chain never forms.
 */
RelationChange addSibling(const std::string& fromName, const std::string& toName, const std::string& category) {
  if (fromName == toName) throw HttpError(400, "A tag cannot be merged into itself");
  Finally flags(refreshFlags);
  Db& d = db();
  return d.transaction([&] {
    const i64 from = ensureTag(fromName, category);
    if (const auto existing = siblingTarget(from))
      throw HttpError(409, "\"" + fromName + "\" is already merged into \"" + tagName(*existing) + "\"");
    const i64 rawTo = ensureTag(toName, category);
    const i64 to = siblingTarget(rawTo).value_or(rawTo);
    if (to == from) throw HttpError(400, "\"" + toName + "\" is already merged into \"" + fromName + "\"");

    std::vector<i64> media = d.ids("SELECT media_id FROM media_tags WHERE tag_id = ?", from);
    // Where both tags are on an item the stronger link stays, and a link the target was vetoed for does
    // not sneak back in under the old name.
    d.run("INSERT INTO media_tags (media_id, tag_id, confidence, source) SELECT media_id, ?1, confidence, source FROM media_tags f"
          " WHERE f.tag_id = ?2 AND (f.source = 'user' OR " + notVetoed("f.media_id", "?1") + ")" +
              upsert(rankOf("excluded.source") + " > " + rankOf("media_tags.source")),
          to, from);
    d.run("DELETE FROM media_tags WHERE tag_id = ?", from);
    moveCharacters(from, to);
    d.run("INSERT INTO media_tag_vetoes (media_id, tag_id, created_at) SELECT media_id, ?, created_at FROM media_tag_vetoes"
          " WHERE tag_id = ? AND true ON CONFLICT DO NOTHING", to, from);
    d.run("DELETE FROM media_tag_vetoes WHERE tag_id = ?", from);
    d.run("INSERT OR IGNORE INTO tag_implications (tag_id, implies_tag_id, created_at)"
          " SELECT ?, implies_tag_id, created_at FROM tag_implications WHERE tag_id = ? AND implies_tag_id != ?", to, from, to);
    d.run("INSERT OR IGNORE INTO tag_implications (tag_id, implies_tag_id, created_at)"
          " SELECT tag_id, ?, created_at FROM tag_implications WHERE implies_tag_id = ? AND tag_id != ?", to, from, to);
    d.run("DELETE FROM tag_implications WHERE tag_id = ? OR implies_tag_id = ?", from, from);
    if (hasImplicationLoop())
      throw HttpError(400, "Merging \"" + fromName + "\" into \"" + toName + "\" would make their implications loop");
    // Discover's boost, less or mute on the old name, unless the target has its own.
    const std::string fromTag = tagName(from), toTag = tagName(to);
    d.run("UPDATE OR IGNORE tag_preferences SET tag = ? WHERE tag = ?", toTag, fromTag);
    d.run("DELETE FROM tag_preferences WHERE tag = ?", fromTag);
    // The old name no longer shows anywhere, so a label it keeps would only block others from using it.
    const auto label = d.getText("SELECT display_name FROM tags WHERE id = ?", from);
    d.run("UPDATE tags SET display_name = NULL WHERE id = ?", from);
    d.run("UPDATE tags SET display_name = COALESCE(display_name, ?) WHERE id = ?", label, to);
    d.run("UPDATE tag_siblings SET to_tag_id = ? WHERE to_tag_id = ?", to, from);
    d.run("INSERT INTO tag_siblings (from_tag_id, to_tag_id, created_at) VALUES (?, ?, ?)", from, to, nowMs());
    const auto affected = mediaAffectedBy(to);
    media.insert(media.end(), affected.begin(), affected.end());
    return RelationChange{{from, to}, unique(std::move(media)), false};
  });
}

void removeSibling(const std::string& fromName) {
  const auto from = findTag(fromName);
  if (!from || !db().run("DELETE FROM tag_siblings WHERE from_tag_id = ?", *from))
    throw HttpError(404, "\"" + fromName + "\" is not merged into another tag");
  refreshFlags();
}

RelationChange addImplication(const std::string& name, const std::string& impliesName, const std::string& category) {
  Finally flags(refreshFlags);
  return db().transaction([&] {
    const i64 fromTag = ensureTag(name, "general"), toTag = ensureTag(impliesName, category);
    const i64 from = siblingTarget(fromTag).value_or(fromTag), to = siblingTarget(toTag).value_or(toTag);
    if (from == to) throw HttpError(400, "A tag cannot imply itself");
    if (implies(to, from)) throw HttpError(400, "\"" + tagName(to) + "\" already implies \"" + tagName(from) + "\", so this would loop");
    if (!db().run("INSERT INTO tag_implications (tag_id, implies_tag_id, created_at) VALUES (?, ?, ?) ON CONFLICT DO NOTHING", from, to, nowMs()))
      throw HttpError(409, "\"" + tagName(from) + "\" already implies \"" + tagName(to) + "\"");
    return RelationChange{{}, mediaAffectedBy(from), false};
  });
}

RelationChange removeImplication(const std::string& name, const std::string& impliesName) {
  auto lookup = [](const std::string& n) {
    const auto id = findTag(n);
    return id ? std::optional(siblingTarget(*id).value_or(*id)) : std::nullopt;
  };
  const auto from = lookup(name), to = lookup(impliesName);
  if (!from || !to || !db().run("DELETE FROM tag_implications WHERE tag_id = ? AND implies_tag_id = ?", *from, *to))
    throw HttpError(404, "\"" + name + "\" does not imply \"" + impliesName + "\"");
  refreshFlags();
  return {{}, mediaAffectedBy(*from), true};
}

Json listRelations() {
  auto read = [](const std::string& sql, const char* first, const char* second) {
    Json out = Json::array();
    for (auto c = db().query(sql); c.next();) {
      auto info = [&](int at) { return Json{{"name", c.s(at)}, {"category", c.s(at + 1)}, {"displayName", c.json(at + 2)}}; };
      out.push_back({{first, info(0)}, {second, info(3)}, {"createdAt", c.i(6)}});
    }
    return out;
  };
  const std::string columns = "SELECT a.name, a.category, a.display_name, b.name, b.category, b.display_name, r.created_at FROM ";
  return {{"siblings", read(columns + "tag_siblings r JOIN tags a ON a.id = r.from_tag_id JOIN tags b ON b.id = r.to_tag_id ORDER BY b.name, a.name",
                            "from", "to")},
          {"implications", read(columns + "tag_implications r JOIN tags a ON a.id = r.tag_id JOIN tags b ON b.id = r.implies_tag_id"
                                          " ORDER BY a.name, b.name", "tag", "implies")}};
}

}  // namespace sakuya
