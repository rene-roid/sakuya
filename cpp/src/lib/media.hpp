#pragma once
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/db.hpp"
#include "core/json.hpp"

namespace sakuya {

/** A whole row of the media table. */
struct MediaRow {
  i64 id = 0;
  i64 libraryId = 0;
  std::string source;  // "folder" or "upload"
  std::string path;
  std::string filename;
  std::string type;  // "image" or "video"
  std::optional<i64> width, height;
  i64 sizeBytes = 0;
  std::optional<double> durationSeconds;
  std::optional<std::string> contentHash;
  std::optional<i64> mtime;
  i64 createdAt = 0;
  std::optional<i64> indexedAt, taggedAt, transcodedAt, spriteFrames, spriteAt, thumbAt;
  std::optional<std::string> perceptualHash, sourceUrl;
  std::optional<i64> sidecarMtime;
  std::optional<std::string> fileId;
  bool isVideo() const { return type == "video"; }
};

std::optional<MediaRow> findMedia(i64 id);
/** A 404 when there is none. */
MediaRow mediaOr404(i64 id);
/** Rows for a list of ids, one query per 900. Ids without a row are absent: bulk routes report those one by one. */
std::unordered_map<i64, MediaRow> mediaRowsByIds(const std::vector<i64>& ids);
/** Rows matching a condition on `media` ("library_id = ? AND …"). */
std::vector<MediaRow> mediaWhere(const std::string& condition, const Values& params = {});
/** Ids of media matching a condition on `media`, within one library when given. */
std::vector<i64> mediaIdsWhere(const std::string& condition, std::optional<i64> libraryId = {});

/** SQLite allows 32,766 parameters; this keeps lists well under and each statement quick to plan. */
constexpr std::size_t ID_CHUNK = 900;

/**
 * A media row as the API shows it. Append WHERE / ORDER BY to `MEDIA_SELECT` (the table is `m`) and pass
 * the cursor to `mediaJson`; more columns may not be added.
 */
extern const std::string MEDIA_SELECT;
Json mediaJson(const Cursor& c);

/** One in a list, as the text `mediaJson` would become. */
struct MediaItem {
  i64 id;
  std::string text;
  explicit MediaItem(const Cursor& c);
  void add(std::string_view key, std::string_view value);
  void add(std::string_view key, bool value);
};
using MediaItems = std::vector<MediaItem>;
/** A list of them for a response. */
Json written(const MediaItems& items);
/** MEDIA_SELECT plus `tail`, all rows. */
template <class... Args>
MediaItems mediaList(const std::string& tail, const Args&... args);
/** The media in `ids`, in that order, skipping any that are gone. */
MediaItems mediaInOrder(const std::vector<i64>& ids);

/** The per-item result of a bulk change: one bad row never fails the rest. */
struct BulkResult {
  i64 updated = 0;
  Json failed = Json::array();
  void fail(i64 id, const std::string& error) { failed.push_back({{"id", id}, {"error", error}}); }
  Json json() const { return {{"ok", true}, {"updated", updated}, {"failed", failed}}; }
};

/** Something the Discover taste profile is built from has changed: a like, a view, a tag. */
void bumpTasteVersion();
i64 tasteVersion();

Db& db();
template <class... Args>
MediaItems mediaList(const std::string& tail, const Args&... args) {
  MediaItems out;
  for (Cursor c = db().query(MEDIA_SELECT + tail, args...); c.next();) out.emplace_back(c);
  return out;
}

}  // namespace sakuya
