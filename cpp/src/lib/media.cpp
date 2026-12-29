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

namespace {

/** The fields of a row in order: `add(key, value)` with a number, bool or text, or `add.column(key, n)`. */
template <class Add>
void eachField(const Cursor& c, Add& add) {
  add("id", c.i(0));
  add("libraryId", c.i(1));
  add("source", c.sv(2));
  add("path", c.sv(3));
  add("filename", c.sv(4));
  add("type", c.sv(5));
  add.column("width", 6);
  add.column("height", 7);
  add("sizeBytes", c.i(8));
  add.column("durationSeconds", 9);
  if (!c.isNull(10) && c.i(11)) {
    const i64 frames = c.i(10);
    add.object("sprite", {{"frames", frames},
                          {"intervalSeconds", frames ? std::round(c.d(9) / double(frames) * 1000) / 1000 : 0.0},
                          {"version", c.i(11)}});
  }
  add.column("thumbAt", 12);
  add("createdAt", c.i(13));
  add.column("indexedAt", 14);
  add.column("taggedAt", 15);
  add.column("lastViewedAt", 16);
  add("viewProgress", c.d(17));
  add("viewCount", c.i(18));
  add("watchedSeconds", c.d(19));
  add("dwellSeconds", c.d(20));
  add("liked", c.i(21) != 0);
  add.column("likedAt", 22);
  add.column("perceptualHash", 23);
  add("tagCount", c.i(24));
  if (!c.isNull(25)) add("libraryName", c.sv(25));
}

struct ToJson {
  const Cursor& c;
  // The underlying list: `out[key] = …` looks through every key before it each time.
  Json::object_t out;
  template <class T>
  void operator()(const char* key, T value) { out.emplace_back(key, Json(value)); }
  void operator()(const char* key, std::string_view value) { out.emplace_back(key, std::string(value)); }
  void column(const char* key, int n) { out.emplace_back(key, c.json(n)); }
  void object(const char* key, Json value) { out.emplace_back(key, std::move(value)); }
};

struct ToText {
  const Cursor& c;
  std::string& out;
  void key(std::string_view name) {
    out += out.empty() ? "{\"" : ",\"";
    out += name;
    out += "\":";
  }
  void operator()(const char* name, i64 value) { key(name), writeInteger(out, value); }
  void operator()(const char* name, double value) { key(name), writeNumber(out, value); }
  void operator()(const char* name, bool value) { key(name), out += value ? "true" : "false"; }
  void operator()(const char* name, std::string_view value) { key(name), writeText(out, value); }
  void column(const char* name, int n) { key(name), c.write(out, n); }
  void object(const char* name, const Json& value) { key(name), dumpTo(out, value); }
};

}  // namespace

Json mediaJson(const Cursor& c) {
  ToJson to{c, {}};
  to.out.reserve(26);
  eachField(c, to);
  return Json(std::move(to.out));
}

MediaItem::MediaItem(const Cursor& c) : id(c.i(0)) {
  text.reserve(800);
  ToText to{c, text};
  eachField(c, to);
  text += '}';
}
void MediaItem::add(std::string_view key, std::string_view value) {
  text.back() = ',';
  writeText(text, key);
  text += ':';
  writeText(text, value);
  text += '}';
}
void MediaItem::add(std::string_view key, bool value) {
  text.back() = ',';
  writeText(text, key);
  text += value ? ":true}" : ":false}";
}

Json written(const MediaItems& items) {
  std::string out = "[";
  std::size_t size = 2;
  for (const auto& item : items) size += item.text.size() + 1;
  out.reserve(size);
  for (const auto& item : items) {
    if (out.size() > 1) out += ',';
    out += item.text;
  }
  out += ']';
  return written(out);
}

MediaItems mediaInOrder(const std::vector<i64>& ids) {
  std::unordered_map<i64, std::size_t> at;
  MediaItems found, out;
  for (const auto& part : chunked(ids, ID_CHUNK))
    for (Cursor c = db().query(MEDIA_SELECT + "WHERE m.id IN (" + placeholders(part.size()) + ")", part); c.next();) {
      at.emplace(c.i(0), found.size());
      found.emplace_back(c);
    }
  out.reserve(ids.size());
  // Copied: an id may be asked for twice.
  for (const i64 id : ids)
    if (const auto it = at.find(id); it != at.end()) out.push_back(found[it->second]);
  return out;
}

static i64 taste = 0;
void bumpTasteVersion() { taste++; }
i64 tasteVersion() { return taste; }

}  // namespace sakuya
