#include "lib/media.hpp"

#include <cmath>

#include "app/database.hpp"

namespace sakuya {

#define ROW_COLUMNS \
  "id, library_id, source, path, filename, type, width, height, size_bytes, duration_seconds, content_hash, mtime, created_at," \
  " indexed_at, tagged_at, transcoded_at, sprite_frames, sprite_at, thumb_at, perceptual_hash, source_url, sidecar_mtime, file_id"

static MediaRow readRow(const Cursor& c) {
  MediaRow r;
  r.id = c.i(0);
  r.libraryId = c.i(1);
  r.source = c.s(2);
  r.path = c.s(3);
  r.filename = c.s(4);
  r.type = c.s(5);
  r.width = c.oi(6);
  r.height = c.oi(7);
  r.sizeBytes = c.i(8);
  r.durationSeconds = c.od(9);
  r.contentHash = c.os(10);
  r.mtime = c.oi(11);
  r.createdAt = c.i(12);
  r.indexedAt = c.oi(13);
  r.taggedAt = c.oi(14);
  r.transcodedAt = c.oi(15);
  r.spriteFrames = c.oi(16);
  r.spriteAt = c.oi(17);
  r.thumbAt = c.oi(18);
  r.perceptualHash = c.os(19);
  r.sourceUrl = c.os(20);
  r.sidecarMtime = c.oi(21);
  r.fileId = c.os(22);
  return r;
}

std::optional<MediaRow> findMedia(i64 id) {
  Cursor c = db().query("SELECT " ROW_COLUMNS " FROM media WHERE id = ?", id);
  return c.next() ? std::optional(readRow(c)) : std::nullopt;
}

MediaRow mediaOr404(i64 id) {
  auto row = findMedia(id);
  if (!row) throw HttpError(404, "Not found");
  return std::move(*row);
}

std::vector<MediaRow> mediaWhere(const std::string& condition, const Values& params) {
  std::vector<MediaRow> out;
  for (Cursor c = db().query("SELECT " ROW_COLUMNS " FROM media WHERE " + condition, params); c.next();) out.push_back(readRow(c));
  return out;
}

std::unordered_map<i64, MediaRow> mediaRowsByIds(const std::vector<i64>& ids) {
  std::unordered_map<i64, MediaRow> out;
  for (const auto& part : chunked(ids, ID_CHUNK))
    for (Cursor c = db().query("SELECT " ROW_COLUMNS " FROM media WHERE id IN (" + placeholders(part.size()) + ")", part); c.next();)
      out.emplace(c.i(0), readRow(c));
  return out;
}

std::vector<i64> mediaIdsWhere(const std::string& condition, std::optional<i64> libraryId) {
  if (!libraryId) return db().ids("SELECT id FROM media WHERE " + condition);
  return db().ids("SELECT id FROM media WHERE library_id = ? AND (" + condition + ")", *libraryId);
}

// Named one by one, so that `mediaJson` can read them by number.
const std::string MEDIA_SELECT =
    "SELECT m.id, m.library_id, m.source, m.path, m.filename, m.type, m.width, m.height, m.size_bytes, m.duration_seconds,"
    " m.sprite_frames, m.sprite_at, m.thumb_at, m.created_at, m.indexed_at, m.tagged_at, m.last_viewed_at, m.view_progress,"
    " m.view_count, m.watched_seconds, m.dwell_seconds, m.liked, m.liked_at, m.perceptual_hash,"
    " (SELECT COUNT(*) FROM media_tags mt WHERE mt.media_id = m.id), l.name"
    " FROM media m LEFT JOIN libraries l ON l.id = m.library_id ";

Json mediaJson(const Cursor& c) {
  // Straight into the underlying list: `out[key] = …` looks through every key before it each time.
  Json::object_t o;
  o.reserve(26);
  auto add = [&](const char* key, Json value) { o.emplace_back(key, std::move(value)); };
  add("id", c.i(0));
  add("libraryId", c.i(1));
  add("source", c.s(2));
  add("path", c.s(3));
  add("filename", c.s(4));
  add("type", c.s(5));
  add("width", c.json(6));
  add("height", c.json(7));
  add("sizeBytes", c.i(8));
  add("durationSeconds", c.json(9));
  if (!c.isNull(10) && c.i(11)) {
    const i64 frames = c.i(10);
    add("sprite", {{"frames", frames},
                   {"intervalSeconds", frames ? std::round(c.d(9) / double(frames) * 1000) / 1000 : 0.0},
                   {"version", c.i(11)}});
  }
  add("thumbAt", c.json(12));
  add("createdAt", c.i(13));
  add("indexedAt", c.json(14));
  add("taggedAt", c.json(15));
  add("lastViewedAt", c.json(16));
  add("viewProgress", c.d(17));
  add("viewCount", c.i(18));
  add("watchedSeconds", c.d(19));
  add("dwellSeconds", c.d(20));
  add("liked", c.i(21) != 0);
  add("likedAt", c.json(22));
  add("perceptualHash", c.json(23));
  add("tagCount", c.i(24));
  if (!c.isNull(25)) add("libraryName", c.s(25));
  return Json(std::move(o));
}

std::vector<Json> mediaInOrder(const std::vector<i64>& ids) {
  std::unordered_map<i64, Json> byId;
  for (const auto& part : chunked(ids, ID_CHUNK))
    for (Cursor c = db().query(MEDIA_SELECT + "WHERE m.id IN (" + placeholders(part.size()) + ")", part); c.next();)
      byId.emplace(c.i(0), mediaJson(c));
  std::vector<Json> out;
  out.reserve(byId.size());
  for (const i64 id : ids)
    if (auto it = byId.find(id); it != byId.end()) out.push_back(it->second);
  return out;
}

static i64 taste = 0;
void bumpTasteVersion() { taste++; }
i64 tasteVersion() { return taste; }

}  // namespace sakuya
