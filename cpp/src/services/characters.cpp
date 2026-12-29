#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/unicode.hpp"
#include "core/vectors.hpp"
#include "lib/media.hpp"
#include "services/characterClusters.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

/** Group this often during a job, so that characters appear while a long run is still going. */
constexpr std::size_t CLUSTER_EVERY = 25;
/** A suggestion needs this many solo pictures agreeing, and at least half of the group's solo pictures. */
constexpr i64 SUGGEST_MIN_MEDIA = 2;
constexpr double SUGGEST_MIN_SHARE = 0.5;
/**
 * Measured on Pepper&Carrot pages: the published eps 0.129 chained Carrot into other cats, houses and birds
 * and lumped the mentors with Shichimi; 0.10 with a 0.13 check of the means kept Pepper, Saffron and
 * Coriander clean, leaving 14% of detections unassigned. Splitting too much costs one merge to fix, a mixed
 * group a rejection per face.
 */
constexpr double EPS = 0.1, MERGE_LIMIT = 0.13;
constexpr int CROP_SIZE = 320;

// --- Scanning --------------------------------------------------------------------------------------------

struct Picture {
  std::string image, thumb;
};
Picture pictureOf(i64 mediaId) {
  auto c = db().query("SELECT path, type FROM media WHERE id = ?", mediaId);
  if (!c.next()) throw std::runtime_error("media " + std::to_string(mediaId) + " not found");
  const std::string thumb = thumbPathFor(mediaId);
  return {c.sv(1) == "video" ? thumb : c.s(0), thumb};
}
/** `use` on the original or, when that can't be decoded, on the thumbnail, which always can. */
void withPicture(const Picture& p, const std::function<void(const std::string& path)>& use) {
  try {
    use(p.image);
  } catch (const std::exception&) {
    if (p.image == p.thumb || !exists(p.thumb)) throw;
    use(p.thumb);
  }
}

std::vector<i64> scanOne(i64 mediaId, const CcipParams& params) {
  const Picture picture = pictureOf(mediaId);
  if (!exists(picture.image)) throw std::runtime_error("no image to scan for media " + std::to_string(mediaId));
  std::vector<DetectedCharacter> found;
  withPicture(picture, [&](const std::string& path) { found = detectCharacters(path, params); });
  return saveDetections(mediaId, found);
}

// --- Tags ------------------------------------------------------------------------------------------------

/** The counts of `tags` and of what they imply on `media`. */
void refreshTags(std::vector<i64> tags, const std::unordered_set<i64>& media) {
  const auto implied = recomputeImplied({media.begin(), media.end()});
  tags.insert(tags.end(), implied.begin(), implied.end());
  refreshUsageCounts(tags);
}

/**
 * Make a named character's tag sit on exactly the media its accepted detections are on, except where the user
 * took it off by hand. Its links have a source of their own, which a retag leaves alone. A link the AI made
 * for the same tag is taken over, so that a retag can't remove it, and handed back when the character lets go
 * of that item.
 */
void syncLinks(const std::vector<i64>& characterIds) {
  std::vector<i64> tags;
  std::unordered_set<i64> touched;
  db().transaction([&] {
    for (const i64 id : characterIds) {
      const auto tag = db().getInt("SELECT tag_id FROM characters WHERE id = ?", id);
      if (!tag) continue;
      tags.push_back(*tag);
      const std::string members = "SELECT media_id FROM character_detections WHERE character_id = ? AND assignment != 'rejected'";
      for (const i64 media : db().ids(members, id)) {
        touched.insert(media);
        linkTag(media, *tag, TagSource::Character);
      }
      for (const auto& [media, _] : releaseLinks(TagSource::Character, "tag_id = ? AND media_id NOT IN (" + members + ")", {*tag, id}))
        touched.insert(media);
    }
  });
  refreshTags(std::move(tags), touched);
}

/** Drop the links a character wrote for a tag it no longer carries. */
void unlinkCharacterTag(i64 tagId) {
  std::unordered_set<i64> touched;
  db().transaction([&] {
    for (const auto& [media, _] : releaseLinks(TagSource::Character, "tag_id = ?", {tagId})) touched.insert(media);
  });
  refreshTags({tagId}, touched);
}

/** Unnamed characters left without detections, because their media were deleted, go. */
void pruneEmpty() {
  db().run("DELETE FROM characters WHERE tag_id IS NULL AND NOT EXISTS"
           " (SELECT 1 FROM character_detections d WHERE d.character_id = characters.id AND d.assignment != 'rejected')");
}

/**
 * Grouping passes of all jobs take turns: one starting during another's comparisons would not see the
 * characters it is about to make, and split one character in two.
 */
Clustered clusterInTurn(const std::vector<i64>& newIds, const CcipParams& params, DetectionVectors& vectors) {
  static bool busy = false;
  static Signal& freed = *new Signal;
  freed.wait([] { return !busy; });
  busy = true;
  Finally next([] {
    busy = false;
    freed.notifyAll();
  });
  return clusterDetections(newIds, params, &vectors);
}

// --- Reading ---------------------------------------------------------------------------------------------

std::string cropUrl(i64 detectionId) { return "/api/characters/crops/" + std::to_string(detectionId); }

const std::string SUMMARY_SELECT =
    "SELECT c.id, c.tag_id, t.name, t.display_name, c.hidden, c.created_at, COALESCE(c.cover_detection_id,"
    " (SELECT d2.id FROM character_detections d2 WHERE d2.character_id = c.id AND d2.assignment != 'rejected'"
    "  ORDER BY d2.score DESC, d2.id LIMIT 1)),"
    " COUNT(d.id), COUNT(DISTINCT d.media_id) AS media"
    " FROM characters c LEFT JOIN tags t ON t.id = c.tag_id"
    " LEFT JOIN character_detections d ON d.character_id = c.id AND d.assignment != 'rejected' ";

using Suggestions = std::unordered_map<i64, Json>;

Json summaryJson(const Cursor& c, const Suggestions& suggestions) {
  const bool named = !c.isNull(1);
  const auto suggestion = suggestions.find(c.i(0));
  return {{"id", c.i(0)},
          {"tagId", c.json(1)},
          {"name", c.json(2)},
          {"displayName", c.json(3)},
          {"hidden", c.i(4) == 1},
          {"createdAt", c.i(5)},
          {"mediaCount", c.i(8)},
          {"detectionCount", c.i(7)},
          {"coverDetectionId", c.json(6)},
          {"coverUrl", c.isNull(6) ? Json() : Json(cropUrl(c.i(6)))},
          {"suggestion", named || suggestion == suggestions.end() ? Json() : suggestion->second}};
}

/**
 * For unnamed characters (all, or one): the tagger's character tag that most of the group's `solo` pictures
 * carry. Only the AI's own links count, so a suggestion is never an echo of another character's name.
 */
Suggestions suggestionsFor(std::optional<i64> characterId = {}) {
  Values params;
  if (characterId) params.push_back(*characterId);
  Suggestions out;
  for (auto c = db().query(
           "WITH cm AS ("
           "  SELECT DISTINCT d.character_id, d.media_id FROM character_detections d"
           "  JOIN characters c ON c.id = d.character_id AND c.tag_id IS NULL"
           "  WHERE d.assignment != 'rejected'" + std::string(characterId ? " AND d.character_id = ?" : "") + "),"
           " solo AS ("
           "  SELECT cm.character_id, cm.media_id FROM cm JOIN media_tags mt ON mt.media_id = cm.media_id"
           "  JOIN tags st ON st.id = mt.tag_id AND st.name = 'solo'),"
           " totals AS (SELECT character_id, COUNT(*) AS n FROM solo GROUP BY character_id)"
           " SELECT solo.character_id, t.name, t.display_name, COUNT(*) AS c, totals.n"
           " FROM solo JOIN totals ON totals.character_id = solo.character_id"
           " JOIN characters ch ON ch.id = solo.character_id"
           " JOIN media_tags mt ON mt.media_id = solo.media_id AND mt.source = 'ai'"
           " JOIN tags t ON t.id = mt.tag_id AND t.category = 'character' AND t.name IS NOT ch.dismissed_suggestion"
           " GROUP BY solo.character_id, t.id ORDER BY c DESC, t.name",
           params);
       c.next();) {
    const i64 agree = c.i(3), solo = c.i(4);
    if (agree < SUGGEST_MIN_MEDIA || double(agree) / double(solo) < SUGGEST_MIN_SHARE) continue;
    // Best first, so later ones for the same character are left out.
    out.try_emplace(c.i(0), Json{{"tag", c.s(1)}, {"displayName", c.json(2)}, {"mediaCount", agree}, {"soloCount", solo}});
  }
  return out;
}

const std::string DETECTION_SELECT =
    "SELECT d.id, d.media_id, d.x, d.y, d.w, d.h, d.score, d.character_id, d.assignment, t.name, t.display_name"
    " FROM character_detections d LEFT JOIN characters c ON c.id = d.character_id LEFT JOIN tags t ON t.id = c.tag_id ";

Json detectionJson(const Cursor& c) {
  const bool rejected = c.sv(8) == "rejected";
  return {{"id", c.i(0)},
          {"mediaId", c.i(1)},
          {"bbox", {{"x", c.d(2)}, {"y", c.d(3)}, {"w", c.d(4)}, {"h", c.d(5)}}},
          {"score", c.d(6)},
          {"characterId", c.json(7)},
          {"characterName", rejected ? Json() : c.json(9)},
          {"characterDisplayName", rejected ? Json() : c.json(10)},
          {"assignment", c.s(8)},
          {"cropUrl", cropUrl(c.i(0))}};
}
/** DETECTION_SELECT plus `tail`. */
template <class... Args>
Json detections(const std::string& tail, const Args&... args) {
  Json out = Json::array();
  for (auto c = db().query(DETECTION_SELECT + tail, args...); c.next();) out.push_back(detectionJson(c));
  return out;
}
Json detectionById(i64 id) { return detections("WHERE d.id = ?", id).at(0); }

Json nextOffset(i64 offset, std::size_t shown, i64 total) {
  const i64 next = offset + i64(shown);
  return next < total ? Json(next) : Json();
}

// --- Rows ------------------------------------------------------------------------------------------------

struct CharacterRow {
  std::optional<i64> tagId, cover;
};
CharacterRow characterOr404(i64 id) {
  auto c = db().query("SELECT tag_id, cover_detection_id FROM characters WHERE id = ?", id);
  if (!c.next()) throw HttpError(404, "Character not found");
  return {c.oi(0), c.oi(1)};
}

struct DetectionRow {
  std::optional<i64> characterId;
  bool rejected;
};
DetectionRow detectionOr404(i64 id) {
  auto c = db().query("SELECT character_id, assignment FROM character_detections WHERE id = ?", id);
  if (!c.next()) throw HttpError(404, "Detection not found");
  return {c.oi(0), c.sv(1) == "rejected"};
}

std::string normalizedName(const std::string& raw) {
  std::string name = normalizeTagName(raw);
  if (name.empty()) throw HttpError(400, "Name is required");
  return name;
}

std::string suggestedTag(i64 id) {
  characterOr404(id);
  const auto found = suggestionsFor(id);
  if (found.empty()) throw HttpError(409, "This character has no name suggestion");
  return found.at(id).at("tag").get<std::string>();
}

void writeCrop(const std::string& source, const Box& box, const std::string& file) {
  const ImageInfo info = imageInfo(source);
  auto pixels = [](double share, int size) { return int(std::floor(share * size + 0.5)); };
  ImageOptions o;
  const int left = std::min(std::max(pixels(box.x, info.width), 0), info.width - 1);
  const int top = std::min(std::max(pixels(box.y, info.height), 0), info.height - 1);
  o.crop = {left, top, std::max(1, std::min(pixels(box.w, info.width), info.width - left)),
            std::max(1, std::min(pixels(box.h, info.height), info.height - top))};
  o.width = o.height = CROP_SIZE;
  o.withoutEnlargement = true;
  const std::string webp = Image::open(source, o).webp(82);
  makeDirs(dirname(file));
  writeFileAtomic(file, webp);
}

}  // namespace

std::vector<i64> unscannedMediaIds(std::optional<i64> libraryId) {
  const std::string unscanned = "SELECT id FROM media m WHERE NOT EXISTS (SELECT 1 FROM character_scans s WHERE s.media_id = m.id)";
  return libraryId ? db().ids(unscanned + " AND m.library_id = ? ORDER BY id", *libraryId) : db().ids(unscanned + " ORDER BY id");
}

Json characterStatus() {
  const bool downloading = characterModelsDownloading(), ready = !downloading && characterModelsReady();
  return {{"status", downloading ? "downloading" : ready ? "ready" : "absent"},
          {"enabled", characterDetectionEnabled()},
          {"modelSizeBytes", ready ? Json(characterModelBytes()) : Json()},
          // A scan mark goes when its media does, so what is left over has not been scanned.
          {"pendingCount", db().count("SELECT COUNT(*) FROM media") - db().count("SELECT COUNT(*) FROM character_scans")},
          {"detectionCount", db().count("SELECT COUNT(*) FROM character_detections")},
          {"characterCount", db().count("SELECT COUNT(*) FROM characters")}};
}

std::vector<i64> saveDetections(i64 mediaId, const std::vector<DetectedCharacter>& found) {
  return db().transaction([&] {
    std::vector<i64> ids;
    if (db().getInt("SELECT 1 FROM character_scans WHERE media_id = ?", mediaId)) return ids;
    const i64 now = nowMs();
    for (const auto& d : found) {
      db().run("INSERT INTO character_detections (media_id, x, y, w, h, score, embedding, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", mediaId,
               d.box.x, d.box.y, d.box.w, d.box.h, d.score, packFloat16(d.embedding), now);
      ids.push_back(db().lastId());
    }
    db().run("INSERT INTO character_scans (media_id, scanned_at, detections) VALUES (?, ?, ?)", mediaId, now, ids.size());
    return ids;
  });
}

Clustered clusterDetections(const std::vector<i64>& newIds, const CcipParams& params, DetectionVectors* vectors) {
  if (newIds.empty()) return {};
  DetectionVectors own;
  if (!vectors) vectors = &own;
  std::vector<std::pair<i64, std::optional<i64>>> rows;
  for (auto c = db().query("SELECT id, character_id FROM character_detections WHERE assignment != 'rejected'"); c.next();) rows.emplace_back(c.i(0), c.oi(1));

  std::vector<ClusterNode> nodes;
  nodes.reserve(rows.size());
  std::size_t dims = 0, decoded = 0;
  for (const auto& [id, characterId] : rows) {
    auto known = vectors->find(id);
    if (known == vectors->end()) {
      if (++decoded % 1000 == 0) yieldLock();
      auto c = db().query("SELECT embedding FROM character_detections WHERE id = ?", id);
      if (!c.next()) continue;  // its media went away meanwhile
      known = vectors->emplace(id, normalize(unpackFloat16(c.blob(0)))).first;
    }
    if (!dims) dims = known->second.size();
    if (known->second.size() != dims) throw std::runtime_error("detections of two different models");
    nodes.push_back({id, known->second.data(), characterId});
  }

  ClusterResult result;
  {
    Unlocked comparing;
    const ClusterParams how{EPS, EPS, MERGE_LIMIT, std::size_t(params.minSamples), params.diffA, params.diffB};
    result = clusterIncrementally(nodes, dims, {newIds.begin(), newIds.end()}, how);
  }

  std::unordered_set<i64> grown;
  db().transaction([&] {
    auto assign = [](i64 characterId, i64 detectionId) {
      db().run("UPDATE character_detections SET character_id = ?, assignment = 'auto'"
               " WHERE id = ? AND character_id IS NULL AND assignment != 'rejected'", characterId, detectionId);
    };
    for (const auto& [detectionId, characterId] : result.assigned) {
      // Merged or deleted while this was comparing.
      if (!db().getInt("SELECT 1 FROM characters WHERE id = ?", characterId)) continue;
      assign(characterId, detectionId);
      grown.insert(characterId);
    }
    for (const auto& group : result.created) {
      db().run("INSERT INTO characters (created_at) VALUES (?)", nowMs());
      const i64 id = db().lastId();
      for (const i64 detectionId : group) assign(id, detectionId);
    }
  });
  syncLinks({grown.begin(), grown.end()});
  return {result.assigned.size(), result.created.size()};
}

std::string runCharacterJob(JobHandle& job, const std::vector<i64>& mediaIds) {
  if (!characterModelsReady())
    throw std::runtime_error("Character models are not downloaded. Download them in Settings > AI Tagging first.");
  const CcipParams params = loadCcipParams();
  job.update({.total = i64(mediaIds.size()), .log = "Looking for characters in " + std::to_string(mediaIds.size()) + " files…"});
  std::vector<i64> pending;
  DetectionVectors vectors;
  auto place = [&] { clusterInTurn(std::exchange(pending, {}), params, vectors); };
  std::size_t found = 0, empty = 0;
  const int errors = eachWithProgress(
      job, mediaIds.size(),
      [](std::size_t done, std::size_t total) { return "Looked for characters in " + std::to_string(done) + "/" + std::to_string(total) + " files…"; },
      [&](std::size_t i) { return "character detection failed for media " + std::to_string(mediaIds[i]) + ":"; },
      [&](std::size_t i) {
        const auto ids = scanOne(mediaIds[i], params);
        found += ids.size();
        if (ids.empty()) empty++;
        pending.insert(pending.end(), ids.begin(), ids.end());
        if (pending.size() >= CLUSTER_EVERY) place();
      });
  place();
  pruneEmpty();
  return "Completed. " + std::to_string(i64(mediaIds.size()) - errors) + " files scanned, " + std::to_string(found) + " characters found, " +
         std::to_string(empty) + " files with none" + (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
}

// --- Reading ---------------------------------------------------------------------------------------------

Json listCharacters(bool includeHidden) {
  const Suggestions suggestions = suggestionsFor();
  Json named = Json::array(), suggested = Json::array(), unnamed = Json::array();
  for (auto c = db().query(SUMMARY_SELECT + (includeHidden ? "" : "WHERE c.hidden = 0 ") + "GROUP BY c.id ORDER BY media DESC, c.id"); c.next();) {
    Json summary = summaryJson(c, suggestions);
    if (!c.isNull(2)) named.push_back(std::move(summary));
    else if (!c.i(7)) continue;
    else if (!summary["suggestion"].is_null()) suggested.push_back(std::move(summary));
    else unnamed.push_back(std::move(summary));
  }
  return {{"named", std::move(named)},
          {"suggested", std::move(suggested)},
          {"unnamed", std::move(unnamed)},
          {"unassignedCount", db().count("SELECT COUNT(*) FROM character_detections WHERE character_id IS NULL")},
          {"tagOnly", db().rows("SELECT t.name, t.category, t.display_name AS displayName, t.usage_count AS count FROM tags t"
                                " WHERE t.category = 'character' AND t.usage_count > 0"
                                " AND NOT EXISTS (SELECT 1 FROM characters c WHERE c.tag_id = t.id)"
                                " ORDER BY t.usage_count DESC, t.name")}};
}

Json getCharacter(i64 id) {
  const Suggestions suggestions = suggestionsFor(id);
  auto c = db().query(SUMMARY_SELECT + "WHERE c.id = ? GROUP BY c.id", id);
  if (!c.next()) throw HttpError(404, "Character not found");
  return summaryJson(c, suggestions);
}

Json mediaDetections(i64 mediaId) { return detections("WHERE d.media_id = ? ORDER BY d.x, d.id", mediaId); }

Json characterMedia(i64 id, i64 offset, i64 limit) {
  Json character = getCharacter(id);
  const std::string members = "WHERE m.id IN (SELECT media_id FROM character_detections WHERE character_id = ? AND assignment != 'rejected')";
  const i64 total = db().count("SELECT COUNT(*) FROM media m " + members, id);
  Json items = mediaList(members + " ORDER BY m.created_at DESC, m.id DESC LIMIT ? OFFSET ?", id, limit, offset);
  std::vector<i64> ids;
  for (const auto& item : items) ids.push_back(item.at("id").get<i64>());
  Json faces = ids.empty() ? Json::array()
                           : detections("WHERE d.character_id = ? AND d.media_id IN (" + placeholders(ids.size()) + ") ORDER BY d.media_id, d.x", id, ids);
  const Json next = nextOffset(offset, items.size(), total);
  return {{"character", std::move(character)}, {"items", std::move(items)}, {"detections", std::move(faces)}, {"total", total}, {"nextOffset", next}};
}

Json characterDetections(i64 id, i64 offset, i64 limit) {
  characterOr404(id);
  const std::string where = "WHERE d.character_id = ? AND d.assignment != 'rejected'";
  const i64 total = db().count("SELECT COUNT(*) FROM character_detections d " + where, id);
  Json items = detections(where + " ORDER BY d.score DESC, d.id LIMIT ? OFFSET ?", id, limit, offset);
  const Json next = nextOffset(offset, items.size(), total);
  return {{"items", std::move(items)}, {"total", total}, {"nextOffset", next}};
}

// --- Editing ---------------------------------------------------------------------------------------------

Json nameCharacter(i64 id, const std::string& rawName) {
  const std::string name = normalizedName(rawName);
  const CharacterRow character = characterOr404(id);
  std::optional<i64> tagId = findTag(name);
  if (tagId) {
    tagId = resolveSibling(*tagId);
    const std::string category = db().getText("SELECT category FROM tags WHERE id = ?", *tagId).value_or("");
    if (category != "character" && category != "user")
      throw HttpError(409, "“" + name + "” is already a " + category + " tag. Pick another name, like " + name + "_(character).");
    if (category == "user") db().run("UPDATE tags SET category = 'character' WHERE id = ?", *tagId);
  } else {
    tagId = upsertTag(name, "character");
  }
  if (const auto owner = db().getInt("SELECT id FROM characters WHERE tag_id = ? AND id != ?", *tagId, id)) return mergeCharacters(id, *owner);
  if (character.tagId != tagId) {
    if (character.tagId) unlinkCharacterTag(*character.tagId);
    db().run("UPDATE characters SET tag_id = ? WHERE id = ?", *tagId, id);
  }
  syncLinks({id});
  return getCharacter(id);
}

Json acceptSuggestion(i64 id) { return nameCharacter(id, suggestedTag(id)); }

Json dismissSuggestion(i64 id) {
  db().run("UPDATE characters SET dismissed_suggestion = ? WHERE id = ?", suggestedTag(id), id);
  return getCharacter(id);
}

Json mergeCharacters(i64 fromId, i64 intoId) {
  if (fromId == intoId) throw HttpError(400, "Cannot merge a character into itself");
  const CharacterRow from = characterOr404(fromId), into = characterOr404(intoId);
  db().transaction([&] {
    db().run("UPDATE character_detections SET character_id = ? WHERE character_id = ?", intoId, fromId);
    if (!into.cover && from.cover) db().run("UPDATE characters SET cover_detection_id = ? WHERE id = ?", *from.cover, intoId);
    db().run("DELETE FROM characters WHERE id = ?", fromId);
    if (from.tagId && !into.tagId) db().run("UPDATE characters SET tag_id = ? WHERE id = ?", *from.tagId, intoId);
  });
  if (from.tagId && into.tagId && from.tagId != into.tagId) unlinkCharacterTag(*from.tagId);
  syncLinks({intoId});
  return getCharacter(intoId);
}

Json setCharacterHidden(i64 id, bool hidden) {
  characterOr404(id);
  db().run("UPDATE characters SET hidden = ? WHERE id = ?", hidden, id);
  return getCharacter(id);
}

Json setCharacterCover(i64 id, i64 detectionId) {
  characterOr404(id);
  const DetectionRow detection = detectionOr404(detectionId);
  if (detection.characterId != id || detection.rejected) throw HttpError(400, "The cover must be one of this character’s detections");
  db().run("UPDATE characters SET cover_detection_id = ? WHERE id = ?", detectionId, id);
  return getCharacter(id);
}

Json rejectDetection(i64 detectionId) {
  const DetectionRow detection = detectionOr404(detectionId);
  if (!detection.characterId) throw HttpError(409, "Detection is not assigned to a character");
  db().transaction([&] {
    db().run("UPDATE character_detections SET assignment = 'rejected' WHERE id = ?", detectionId);
    db().run("UPDATE characters SET cover_detection_id = NULL WHERE id = ? AND cover_detection_id = ?", *detection.characterId, detectionId);
  });
  syncLinks({*detection.characterId});
  return detectionById(detectionId);
}

Json assignDetection(i64 detectionId, i64 characterId) {
  const DetectionRow detection = detectionOr404(detectionId);
  characterOr404(characterId);
  db().run("UPDATE character_detections SET character_id = ?, assignment = 'user' WHERE id = ?", characterId, detectionId);
  std::vector<i64> changed{characterId};
  if (detection.characterId && *detection.characterId != characterId) changed.insert(changed.begin(), *detection.characterId);
  syncLinks(changed);
  return detectionById(detectionId);
}

Json nameDetection(i64 detectionId, const std::string& rawName) {
  const std::string name = normalizedName(rawName);
  const DetectionRow detection = detectionOr404(detectionId);
  if (detection.characterId && !detection.rejected && !characterOr404(*detection.characterId).tagId) {
    nameCharacter(*detection.characterId, name);
    return detectionById(detectionId);
  }
  if (const auto owner = db().getInt("SELECT c.id FROM characters c JOIN tags t ON t.id = c.tag_id WHERE t.name = ?", name))
    return assignDetection(detectionId, *owner);
  // In one transaction, so that a refused name (a general tag) leaves no empty character behind.
  return db().transaction([&] {
    db().run("INSERT INTO characters (created_at) VALUES (?)", nowMs());
    const i64 id = db().lastId();
    assignDetection(detectionId, id);
    nameCharacter(id, name);
    return detectionById(detectionId);
  });
}

// --- Cut-outs --------------------------------------------------------------------------------------------

// A folder per media item, so that deleting one removes its cut-outs in one go.
std::string characterCropDirFor(i64 mediaId) { return joinPath(app().characterCropsDir, std::to_string(mediaId)); }

std::string detectionCropPath(i64 detectionId) {
  i64 mediaId = 0;
  Box box{};
  {
    auto c = db().query("SELECT media_id, x, y, w, h FROM character_detections WHERE id = ?", detectionId);
    if (!c.next()) throw HttpError(404, "Detection not found");
    mediaId = c.i(0);
    box = {c.d(1), c.d(2), c.d(3), c.d(4)};
  }
  const std::string file = joinPath(characterCropDirFor(mediaId), std::to_string(detectionId) + ".webp");
  if (exists(file)) return file;
  const Picture picture = pictureOf(mediaId);
  Unlocked working;
  withPicture(picture, [&](const std::string& path) { writeCrop(path, box, file); });
  return file;
}

}  // namespace sakuya
