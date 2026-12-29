#include <algorithm>
#include <unordered_map>

#include "app/database.hpp"
#include "app/enums.hpp"
#include "app/jobs.hpp"
#include "core/lock.hpp"
#include "core/unicode.hpp"
#include "core/validate.hpp"
#include "lib/media.hpp"
#include "routes/routes.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

struct TagUse {
  i64 id;
  i64 count;
};

/**
 * How many of a library's items carry each tag, in the order suggestions are shown. Counting takes a few
 * hundred milliseconds on 34,000 items and only changes when an item gains or loses a tag, so every key
 * typed uses it again. Names and categories are not kept: those are read each time.
 */
const std::vector<TagUse>& usesIn(i64 libraryId) {
  static std::unordered_map<i64, std::vector<TagUse>> byLibrary;
  static i64 version = -1;
  if (version != tagLinksVersion()) {
    byLibrary.clear();
    version = tagLinksVersion();
  }
  auto [it, isNew] = byLibrary.try_emplace(libraryId);
  if (isNew)
    // Counted before joining the tags: carrying their rows through the grouping took a third longer.
    for (Cursor c = db().query("WITH counts AS (SELECT mt.tag_id AS id, COUNT(*) AS count FROM media m JOIN media_tags mt ON mt.media_id = m.id"
                               " WHERE m.library_id = ? GROUP BY mt.tag_id)"
                               " SELECT counts.id, counts.count FROM counts JOIN tags t ON t.id = counts.id ORDER BY counts.count DESC, t.name",
                               libraryId);
         c.next();)
      it->second.push_back({c.i(0), c.i(1)});
  return it->second;
}

void listTags(Request& req, Response& res) {
  const Input in(req.queryObject(), true);
  const std::string q = in.maybeText("q").value_or(""), category = in.maybeText("category").value_or("");
  const auto libraryId = in.maybeInteger("libraryId");
  const i64 limit = in.maybeInteger("limit", {1, 100}).value_or(30);
  std::string filters;
  Values params;
  if (!q.empty()) {
    // A tag is also found by the old names merged into it, so typing one suggests what it became.
    filters += " AND (t.name LIKE ? ESCAPE '\\' OR t.display_name LIKE ? ESCAPE '\\' OR t.id IN"
               " (SELECT s.to_tag_id FROM tag_siblings s JOIN tags a ON a.id = s.from_tag_id WHERE a.name LIKE ? ESCAPE '\\'))";
    params.assign(3, likeContains(q));
  }
  if (!category.empty()) {
    const auto categories = split(category, ',');
    filters += " AND t.category IN (" + placeholders(categories.size()) + ")";
    params.insert(params.end(), categories.begin(), categories.end());
  }
  // There are only a few ratings, and all of them are wanted.
  const bool limited = category != "rating";

  Json out = Json::array();
  if (libraryId) {
    std::unordered_map<i64, Json> matching;
    for (Cursor c = db().query("SELECT t.id, t.name, t.category, t.display_name FROM tags t WHERE 1" + filters, params); c.next();)
      matching.emplace(c.i(0), Json{{"name", c.s(1)}, {"category", c.s(2)}, {"displayName", c.json(3)}});
    for (const auto& [id, count] : usesIn(*libraryId)) {
      const auto it = matching.find(id);
      if (it == matching.end()) continue;
      it->second["count"] = count;
      out.push_back(std::move(it->second));
      if (limited && static_cast<i64>(out.size()) == limit) break;
    }
  } else {
    if (limited) params.push_back(limit);
    out = db().rows("SELECT t.name, t.category, t.display_name AS displayName, t.usage_count AS count FROM tags t WHERE t.usage_count > 0" + filters +
                        " ORDER BY t.usage_count DESC, t.name" + (limited ? " LIMIT ?" : ""),
                    params);
  }
  res.json(out);
}

const std::string TAG_INFO = "SELECT name, category, display_name AS displayName FROM tags WHERE ";

/** Category and display name of tags known only by name: filter chips, Discover's reasons. */
void tagInfo(Request& req, Response& res) {
  std::vector<std::string> names;
  for (const auto& raw : split(req.query("names").value_or(""), ','))
    if (std::string name = normalizeTagName(raw); !name.empty() && std::find(names.begin(), names.end(), name) == names.end())
      names.push_back(std::move(name));
  if (names.empty()) return res.json(Json::array());
  if (names.size() > 200) return res.error(400, "At most 200 names per request");
  res.json(db().rows(TAG_INFO + "name IN (" + placeholders(names.size()) + ")", names));
}

void setDisplayName(Request& req, Response& res) {
  const auto id = findTag(normalizeTagName(req.param("name")));
  if (!id) return res.error(404, "Tag not found");
  const Input in(req.body());
  std::string shown;
  if (!in.isNull("displayName")) shown = collapseSpace(trim(in.text("displayName", 0, 100)), " ");
  if (!shown.empty()) {
    // Two tags that read the same on screen couldn't be told apart in a list. An old name merged into this
    // one is free for it to show.
    const Json clash = db().rowOrNull(
        "SELECT name, display_name AS displayName FROM tags WHERE id != ?1 AND (display_name = ?2 COLLATE NOCASE OR name = ?3)"
        " AND id NOT IN (SELECT from_tag_id FROM tag_siblings WHERE to_tag_id = ?1) LIMIT 1",
        *id, shown, normalizeTagName(shown));
    if (!clash.is_null()) {
      const Json& theirs = clash["displayName"];
      if (theirs.is_string() && toLower(theirs.get<std::string>()) == toLower(shown))
        return res.error(409, "\"" + clash["name"].get<std::string>() + "\" is already shown as \"" + theirs.get<std::string>() + "\"");
      return res.error(409, "\"" + shown + "\" is the name of another tag");
    }
  }
  db().run("UPDATE tags SET display_name = ? WHERE id = ?", shown.empty() ? std::nullopt : std::optional(shown), *id);
  res.json(db().rowOrNull(TAG_INFO + "id = ?", *id));
}

/** Above this many items the implied tags are settled by a job and not in the request. */
constexpr std::size_t INLINE_LIMIT = 5000;

/** Bring the implied tags of the media a change of relations reaches up to date. The job, or null. */
Json backfill(RelationChange change, const std::string& label) {
  if (change.mediaIds.size() <= INLINE_LIMIT) {
    auto touched = recomputeImplied(change.mediaIds, change.force);
    touched.insert(touched.end(), change.touchedTags.begin(), change.touchedTags.end());
    refreshUsageCounts(touched);
    return nullptr;
  }
  // The counts of the links that moved are right at once; the job settles the implied ones.
  refreshUsageCounts(change.touchedTags);
  return enqueueJob("tag-relations", label, [change = std::move(change)](JobHandle& job) {
    const i64 total = static_cast<i64>(change.mediaIds.size());
    job.update({.total = total, .log = "Updating " + std::to_string(total) + " items…"});
    std::vector<i64> touched;
    i64 done = 0;
    for (const auto& part : chunked(change.mediaIds, 1000)) {
      const auto more = recomputeImplied(part, change.force);
      touched.insert(touched.end(), more.begin(), more.end());
      job.update({.progress = done += static_cast<i64>(part.size())});
      yieldLock();
    }
    refreshUsageCounts(touched);
    return "Completed. " + std::to_string(total) + " items updated.";
  });
}

void answerRelations(Response& res, Json job) {
  Json body = listRelations();
  body["job"] = std::move(job);
  res.json(body);
}

std::string tagNameIn(const Input& in, const char* key) {
  std::string name = normalizeTagName(in.text(key, 1, 200));
  if (name.empty()) Input::fail(key, "Tag name is empty");
  return name;
}

}  // namespace

void registerTagRoutes(Router& router) {
  router.get("/api/tags", listTags);
  router.get("/api/tags/info", tagInfo);
  router.patch("/api/tags/:name", setDisplayName);

  router.get("/api/tag-relations", [](Request&, Response& res) { res.json(listRelations()); });
  // Every item tagged `from` gets `to` instead, and so does everything tagged later. `category` is for
  // whichever of the two has to be created.
  router.post("/api/tag-relations/siblings", [](Request& req, Response& res) {
    const Input in(req.body());
    const std::string from = tagNameIn(in, "from"), to = tagNameIn(in, "to");
    const std::string category = in.maybeOneOf("category", SAKUYA_TAG_CATEGORIES).value_or("general");
    answerRelations(res, backfill(addSibling(from, to, category), "Merge " + from + " into " + to));
  });
  router.del("/api/tag-relations/siblings/:from", [](Request& req, Response& res) {
    removeSibling(normalizeTagName(req.param("from")));
    answerRelations(res, nullptr);
  });
  router.post("/api/tag-relations/implications", [](Request& req, Response& res) {
    const Input in(req.body());
    const std::string tag = tagNameIn(in, "tag"), implies = tagNameIn(in, "implies");
    const std::string category = in.maybeOneOf("category", SAKUYA_TAG_CATEGORIES).value_or("general");
    answerRelations(res, backfill(addImplication(tag, implies, category), "Apply " + tag + " implies " + implies));
  });
  router.del("/api/tag-relations/implications/:tag/:implies", [](Request& req, Response& res) {
    const std::string tag = normalizeTagName(req.param("tag")), implies = normalizeTagName(req.param("implies"));
    answerRelations(res, backfill(removeImplication(tag, implies), "Remove " + tag + " implies " + implies));
  });
}

}  // namespace sakuya
