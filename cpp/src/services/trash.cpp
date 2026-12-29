#include <charconv>
#include <fstream>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/crypto.hpp"
#include "core/events.hpp"
#include "core/lock.hpp"
#include "lib/sharedRuns.hpp"
#include "services/media_files.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

constexpr i64 RETENTION_MS = TRASH_RETENTION_DAYS * 86'400'000LL;
constexpr i64 PURGE_INTERVAL_MS = 6 * 3'600'000;
constexpr std::size_t MOVES_AT_ONCE = 8;

// Thumbnail, sprite and transcode ride along in a subfolder with no media extension, so they can never
// collide with the trashed file's own name.
constexpr const char* DERIVED = ".derived";
constexpr const char* THUMB = "thumb.webp";
constexpr const char* SPRITE = "sprite.webp";
constexpr const char* TRANSCODE = "transcode.mp4";
constexpr const char* SIDECAR = "sidecar.json";

/** What went wrong with a file, without the two paths the library's own text repeats. */
std::string reasonOf(const std::exception& err) {
  if (const auto* fs = dynamic_cast<const std::filesystem::filesystem_error*>(&err)) return fs->code().message() + " (" + S(fs->path1()) + ")";
  return err.what();
}

std::string base36(i64 value) {
  char text[16];
  return {text, std::to_chars(text, text + sizeof text, value, 36).ptr};
}

/** Where a copy to `to` is written until it is whole. Hidden, so a scan skips one a crash left behind. */
std::string partialPath(const std::string& to) {
  return joinPath(dirname(to), "." + sha1Hex(basename(to)).substr(0, 16) + ".sakuya-partial");
}

/** Whether `copy` holds nothing `original` doesn't: the same bytes, or the first part of them. */
bool isCopyOf(const std::string& copy, const std::string& original) {
  Unlocked reading;
  std::ifstream a(P(copy), std::ios::binary), b(P(original), std::ios::binary);
  std::string bufA(1 << 20, '\0'), bufB(1 << 20, '\0');
  // A read that fails looks like the end of the file, and the copy would be deleted for being one.
  const auto check = [](const std::ifstream& in, const std::string& path) {
    if (!in.is_open() || in.bad()) throw std::runtime_error("could not read " + path);
  };
  while (true) {
    a.read(bufA.data(), std::streamsize(bufA.size()));
    check(a, copy);
    const auto got = a.gcount();
    if (!got) return true;
    b.read(bufB.data(), got);
    check(b, original);
    if (b.gcount() != got || std::string_view(bufA).substr(0, std::size_t(got)) != std::string_view(bufB).substr(0, std::size_t(got))) return false;
  }
}

/** False when there was nothing to move, or it couldn't be: these files can all be made again. */
bool moveIfPresent(const std::string& from, const std::string& to) {
  if (!exists(from)) return false;
  try {
    makeDirs(dirname(to));
    moveFile(from, to);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

void removeTree(const std::string& dir) {
  Unlocked deleting;
  if (!removeAll(dir)) throw std::runtime_error("could not delete " + dir);
}

/**
 * All there is to know about an item, to bring it back with. "feedback" is missing from entries trashed
 * before it was kept; "sidecar" is the name of the gallery-dl file that went with it. Null when it is gone.
 */
Json snapshot(i64 id) {
  Json media = db().rowOrNull("SELECT * FROM media WHERE id = ?", id);
  if (media.is_null()) return media;
  const Json library = db().rowOrNull("SELECT name, thumbnail_media_id AS cover FROM libraries WHERE id = ?", media["library_id"].get<i64>());
  return {
      {"media", std::move(media)},
      {"libraryName", library.is_null() ? Json() : library["name"]},
      {"wasCover", !library.is_null() && library["cover"] == id},
      {"tags", db().rows("SELECT t.name, t.category, mt.source, mt.confidence FROM media_tags mt JOIN tags t ON t.id = mt.tag_id"
                         " WHERE mt.media_id = ?", id)},
      {"vetoes", db().rows("SELECT t.name, t.category, v.created_at AS createdAt FROM media_tag_vetoes v JOIN tags t ON t.id = v.tag_id"
                           " WHERE v.media_id = ?", id)},
      {"boards", db().rows("SELECT board_id AS boardId, added_at AS addedAt FROM board_media WHERE media_id = ?", id)},
      {"feedback", db().rows("SELECT kind, at FROM media_feedback WHERE media_id = ?", id)},
  };
}

/**
 * Entry folders a delete is still filling, or a restore or purge still emptying. A delete writes its rows only
 * once every file has moved, so emptying the trash must not take these for leftovers.
 */
std::unordered_set<std::string> busy;

/** Marks entry folders as busy for a scope. */
class Claim {
 public:
  Claim() = default;
  explicit Claim(std::string dir) { add(std::move(dir)); }
  Claim(const Claim&) = delete;
  ~Claim() {
    for (const auto& dir : dirs_) busy.erase(dir);
  }
  void add(std::string dir) {
    busy.insert(dir);
    dirs_.push_back(std::move(dir));
  }

 private:
  std::vector<std::string> dirs_;
};

std::string freshTrashDir(i64 mediaId, i64 now, Claim& claimed) {
  for (int n = 0;; n++) {
    std::string name = base36(now) + "-" + std::to_string(mediaId) + (n ? "-" + std::to_string(n) : "");
    if (!std::filesystem::create_directory(P(joinPath(trashDir(), name)))) continue;
    claimed.add(name);
    return name;
  }
}

/** Each file derived from media `id` and where it waits in the trash entry `dir`. */
std::vector<std::pair<std::string, std::string>> derivedFiles(i64 id, const std::string& dir) {
  const std::string abs = joinPath(trashDir(), dir, DERIVED);
  return {{thumbPathFor(id), joinPath(abs, THUMB)}, {spritePathFor(id), joinPath(abs, SPRITE)}, {transcodePathFor(id), joinPath(abs, TRANSCODE)}};
}

/** What goes to the trash with a file that is already in the entry `dir`. */
void trashCompanions(i64 id, const std::string& path, const std::string& dir, Json& snap) {
  for (const auto& [live, trashed] : derivedFiles(id, dir)) moveIfPresent(live, trashed);
  const auto sidecar = sidecarOnDisk(path);
  if (sidecar && moveIfPresent(*sidecar, joinPath(trashDir(), dir, DERIVED, SIDECAR))) snap["sidecar"] = basename(*sidecar);
}

struct Trashed {
  const MediaRow* row;
  std::string dir;
  Json snap;
};

/** Take the rows of `ids` out of the library, and record in the same step the ones whose file is in the trash. */
void recordTrashed(const std::vector<i64>& ids, const std::vector<Trashed>& trashed, i64 at) {
  std::unordered_map<i64, const Trashed*> byId;
  for (const auto& entry : trashed) byId[entry.row->id] = &entry;
  removeMediaRows(ids, [&](const std::vector<i64>& part) {
    for (const i64 id : part) {
      const auto it = byId.find(id);
      if (it == byId.end()) continue;
      const auto& [row, dir, snap] = *it->second;
      db().run("INSERT INTO trash (media_id, library_id, filename, type, size_bytes, original_path, trashed_path, trashed_at, media_json)"
               " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
               id, row->libraryId, row->filename, row->type, row->sizeBytes, row->path, dir, at, dump(snap));
    }
  });
}

/** Move what rode along in a trash entry back, except where something is already in its place. */
void putDerivedBack(i64 id, const std::string& original, const std::string& dir, const std::string& sidecar) {
  auto files = derivedFiles(id, dir);
  if (!sidecar.empty()) files.emplace_back(joinPath(dirname(original), sidecar), joinPath(trashDir(), dir, DERIVED, SIDECAR));
  for (const auto& [live, trashed] : files)
    if (!exists(live)) moveIfPresent(trashed, live);
}

/** Undo a move into the trash that never got its trash row. */
void putBack(i64 id, const std::string& original, const std::string& dir, const std::string& sidecar) {
  const std::string abs = joinPath(trashDir(), dir);
  moveFile(joinPath(abs, basename(original)), original);
  putDerivedBack(id, original, dir, sidecar);
  removeTree(abs);
}

/**
 * Why a row's file can't be told to be gone, or nothing when it can. One on a drive that isn't mounted, or in
 * a folder the server can't read right now, still exists.
 */
std::optional<std::string> unreachable(const MediaRow& row, const std::vector<std::string>& roots) {
  for (const auto& root : roots) {
    if (!isUnder(row.path, root)) continue;
    const auto away = exists(root) ? unmountedFolder(row.path, row.indexedAt, root) : root;
    if (away) return *away + " looks like a drive that isn't connected";
  }
  return std::nullopt;
}

TrashOutcome moveToTrash(const std::vector<const MediaRow*>& rows, i64 now, Claim& claimed) {
  TrashOutcome out;
  if (rows.empty()) return out;
  makeDirs(trashDir());
  std::unordered_map<i64, Json> snapshots;
  for (const auto* row : rows) snapshots.emplace(row->id, snapshot(row->id));
  std::vector<Trashed> moved;
  std::vector<i64> gone;
  const auto fail = [&](const MediaRow& row, const std::string& reason) {
    out.failed.push_back({{"id", row.id}, {"error", "Could not move to trash: " + reason}});
  };

  const auto trashOne = [&](const MediaRow& row) {
    Json& snap = snapshots.at(row.id);
    if (snap.is_null()) {  // deleted since the caller looked
      gone.push_back(row.id);
      return;
    }
    const auto roots = db().strings("SELECT path FROM folders WHERE library_id = ?", row.libraryId);
    Presence presence;
    std::optional<std::string> reason;
    {
      Unlocked looking;
      std::string why;
      presence = lookFor(row.path, &why);
      if (presence == Presence::Unknown) reason = why;
      if (presence == Presence::Gone) reason = unreachable(row, roots);
    }
    if (presence != Presence::There) {
      if (reason) fail(row, *reason);
      else gone.push_back(row.id);
      return;
    }
    std::string dir;
    try {
      dir = freshTrashDir(row.id, now, claimed);
      moveFile(row.path, joinPath(trashDir(), dir, basename(row.path)));
    } catch (const std::exception& err) {
      if (!dir.empty()) removeAll(joinPath(trashDir(), dir));
      fail(row, reasonOf(err));
      return;
    }
    // Listed before anything else can fail, so that a file that has moved is always recorded or put back.
    const std::size_t at = moved.size();
    moved.push_back({&row, dir, snap});
    trashCompanions(row.id, row.path, dir, snap);
    moved[at].snap = std::move(snap);
  };
  // A few at a time: one by one, a 500-item delete spent most of its time waiting on each rename.
  std::size_t next = 0;
  try {
    inParallel(std::vector<std::function<void()>>(std::min(MOVES_AT_ONCE, rows.size()), [&] {
      while (next < rows.size()) trashOne(*rows[next++]);
    }));
    for (const auto& entry : moved) out.removed.push_back(entry.row->id);
    out.removed.insert(out.removed.end(), gone.begin(), gone.end());
    recordTrashed(out.removed, moved, now);
  } catch (...) {
    for (const auto& [row, dir, snap] : moved) {
      try {
        // Steps before the failed one are in the trash for good, with their rows.
        if (db().getInt("SELECT 1 FROM trash WHERE trashed_path = ?", dir)) continue;
        putBack(row->id, row->path, dir, snap.value("sidecar", ""));
      } catch (const std::exception& err) {
        logError("[sakuya] could not put " + row->path + " back from the trash: " + err.what());
      }
    }
    throw;
  }
  return out;
}

struct Entry {
  i64 id, mediaId, libraryId;
  std::string filename, type;
  i64 sizeBytes;
  std::string originalPath, dir;
  i64 trashedAt;
};
#define ENTRY_COLUMNS "t.id, t.media_id, t.library_id, t.filename, t.type, t.size_bytes, t.original_path, t.trashed_path, t.trashed_at"
Entry readEntry(const Cursor& c) { return {c.i(0), c.i(1), c.i(2), c.s(3), c.s(4), c.i(5), c.s(6), c.s(7), c.i(8)}; }

Entry entryOr404(i64 id) {
  auto c = db().query("SELECT " ENTRY_COLUMNS " FROM trash t WHERE t.id = ?", id);
  if (!c.next()) throw HttpError(404, "Not in the trash");
  return readEntry(c);
}

std::string trashedFile(const Entry& entry) { return joinPath(trashDir(), entry.dir, basename(entry.originalPath)); }

Json readSnapshot(i64 id) { return Json::parse(db().getText("SELECT media_json FROM trash WHERE id = ?", id).value()); }

/** `photo.jpg` → `photo (restored).jpg`, `photo (restored 2).jpg`, … the first name free on disk and in the index. */
std::string freePath(const std::string& original) {
  const auto taken = [](const std::string& path) { return exists(path) || db().getInt("SELECT 1 FROM media WHERE path = ?", path); };
  if (!taken(original)) return original;
  const std::string ext = extname(original), stem = original.substr(0, original.size() - ext.size());
  for (int n = 1;; n++) {
    std::string candidate = stem + " (restored" + (n > 1 ? " " + std::to_string(n) : "") + ")" + ext;
    if (!taken(candidate)) return candidate;
  }
}

/** `photo.png.json` → `photo (restored).png.json` when `photo.png` came back as `photo (restored).png`. */
std::string renamedSidecar(const std::string& name, const std::string& original, const std::string& target) {
  const auto stem = [](const std::string& path) {
    const std::string base = basename(path);
    return base.substr(0, base.size() - extname(base).size());
  };
  for (const auto& [from, to] : {std::pair(basename(original), basename(target)), std::pair(stem(original), stem(target))})
    if (startsWith(name, from)) return to + name.substr(from.size());
  return name;
}

TagSource sourceFrom(const std::string& name) {
  for (const auto source : {TagSource::User, TagSource::Meta, TagSource::Character, TagSource::Ai, TagSource::Implied})
    if (name == sourceName(source)) return source;
  throw std::runtime_error("unknown tag source " + name);
}

Value valueOf(const Json& value) {
  if (value.is_null()) return nullptr;
  if (value.is_number_float()) return value.get<double>();
  if (value.is_number() || value.is_boolean()) return value.get<i64>();
  return value.get<std::string>();
}

/** The second half of a restore: the file is back at `target`, and now its rows and derived files follow. */
Json bringBackRow(const Entry& entry, const Json& snap, const std::string& target) {
  i64 mediaId = entry.mediaId;
  bool idFree = false;
  std::vector<i64> touchedTags;
  try {
    std::optional<std::string> fileId;
    if (snap.at("media").at("source") == "folder") {
      Unlocked looking;
      const auto stat = statFile(target);
      if (!stat) throw std::runtime_error("could not look at " + target);
      fileId = fileIdOf(target, *stat);
    }
    db().transaction([&] {
      idFree = !db().getInt("SELECT 1 FROM media WHERE id = ?", entry.mediaId);
      std::string columns;
      Values values;
      const auto live = db().strings("SELECT name FROM pragma_table_info('media')");
      for (const auto& column : live) {
        Value value;
        if (column == "path") value = target;
        else if (column == "filename") value = basename(target);
        else if (column == "file_id") value = fileId ? Value(*fileId) : Value(nullptr);
        else if (!snap["media"].contains(column) || (column == "id" && !idFree)) continue;
        else value = valueOf(snap["media"][column]);
        columns += (columns.empty() ? "" : ", ") + column;
        values.push_back(std::move(value));
      }
      db().run("INSERT INTO media (" + columns + ") VALUES (" + placeholders(values.size()) + ")", values);
      mediaId = db().lastId();

      // Through upsertTag and linkTag, like every other write: a tag merged away while the item sat in the
      // trash comes back as what it was merged into, and implied tags follow today's implications.
      for (const auto& v : snap.at("vetoes"))
        db().run("INSERT OR IGNORE INTO media_tag_vetoes (media_id, tag_id, created_at) VALUES (?, ?, ?)", mediaId,
                 upsertTag(v.at("name"), v.at("category")), v.at("createdAt").get<i64>());
      for (const auto& tag : snap.at("tags")) {
        const TagSource source = sourceFrom(tag.at("source"));
        if (source == TagSource::Implied) continue;
        const i64 id = upsertTag(tag.at("name"), tag.at("category"));
        const Json& confidence = tag.at("confidence");
        linkTag(mediaId, id, source, confidence.is_null() ? std::nullopt : std::optional(confidence.get<double>()));
        touchedTags.push_back(id);
      }
      for (const i64 id : recomputeImplied({mediaId}, true)) touchedTags.push_back(id);
      for (const auto& f : snap.value("feedback", Json::array()))
        db().run("INSERT OR IGNORE INTO media_feedback (media_id, kind, at) VALUES (?, ?, ?)", mediaId, f.at("kind").get<std::string>(),
                 f.at("at").get<i64>());
      for (const auto& b : snap.at("boards"))
        db().run("INSERT OR IGNORE INTO board_media (board_id, media_id, added_at) SELECT id, ?, ? FROM boards WHERE id = ?", mediaId,
                 b.at("addedAt").get<i64>(), b.at("boardId").get<i64>());
      if (snap.at("wasCover") == true)
        db().run("UPDATE libraries SET thumbnail_media_id = ? WHERE id = ? AND thumbnail_media_id IS NULL", mediaId, entry.libraryId);
      db().run("DELETE FROM trash WHERE id = ?", entry.id);
    });
  } catch (...) {
    try {
      moveFile(target, trashedFile(entry));
    } catch (const std::exception& err) {
      logError("[sakuya] could not put " + target + " back in the trash: " + err.what());
    }
    throw;
  }

  // Derived files are named by media id, so they only fit back when the id was reused.
  const std::string derived = joinPath(trashDir(), entry.dir, DERIVED);
  const bool thumbBack = idFree && moveIfPresent(joinPath(derived, THUMB), thumbPathFor(mediaId));
  const bool transcodeBack = idFree && moveIfPresent(joinPath(derived, TRANSCODE), transcodePathFor(mediaId));
  const bool spriteBack = idFree && moveIfPresent(joinPath(derived, SPRITE), spritePathFor(mediaId));
  if (const std::string name = snap.value("sidecar", ""); !name.empty()) {
    const std::string sidecar = joinPath(dirname(target), renamedSidecar(name, entry.originalPath, target));
    if (!exists(sidecar)) moveIfPresent(joinPath(derived, SIDECAR), sidecar);
  }
  db().run("UPDATE media SET thumbnail_path = ?, transcoded_at = CASE WHEN ? THEN transcoded_at ELSE NULL END,"
           " sprite_frames = CASE WHEN ? THEN sprite_frames ELSE NULL END, sprite_at = CASE WHEN ? THEN sprite_at ELSE NULL END WHERE id = ?",
           thumbBack ? std::optional(thumbPathFor(mediaId)) : std::nullopt, transcodeBack, spriteBack, spriteBack, mediaId);
  refreshUsageCounts(touchedTags);
  removeTree(joinPath(trashDir(), entry.dir));
  return {{"ok", true}, {"mediaId", mediaId}, {"path", target}, {"renamed", target != entry.originalPath}};
}

/**
 * Finish the restores a killed server had only moved the file for. Left alone, the file is indexed as a new
 * one and its likes, tags and boards stay in a trash entry that can no longer be restored.
 */
void finishRestores() {
  std::vector<std::pair<Entry, std::string>> cut;
  for (auto c = db().query("SELECT " ENTRY_COLUMNS ", t.restoring_to FROM trash t"
                           " WHERE t.restoring_to IS NOT NULL AND t.library_id IN (SELECT id FROM libraries)");
       c.next();)
    cut.emplace_back(readEntry(c), c.s(9));
  int finished = 0;
  for (const auto& [entry, target] : cut) {
    if (busy.contains(entry.dir)) continue;
    if (!exists(target)) {
      removeAll(partialPath(target));
      continue;
    }
    if (db().getInt("SELECT 1 FROM media WHERE path = ?", target)) continue;
    // Emptied, or restored by hand, while an earlier one was being finished.
    if (!db().getInt("SELECT 1 FROM trash WHERE id = ?", entry.id)) continue;
    Claim claim(entry.dir);
    try {
      const std::string source = trashedFile(entry);
      if (const auto there = statFile(source)) {
        // Copied to another drive, and killed before the one in the trash was deleted.
        const auto here = statFile(target);
        if (!here || there->size != here->size || !isCopyOf(source, target)) continue;
        removeFile(source);
      }
      bringBackRow(entry, readSnapshot(entry.id), target);
      finished++;
    } catch (const std::exception& err) {
      logError("[sakuya] could not finish restoring " + target + ": " + err.what());
    }
  }
  if (finished) logInfo("[sakuya] finished " + std::to_string(finished) + " restores from the trash that were cut short");
}

struct Orphan {
  std::string dir;
  i64 time, mediaId;
};

/** What freshTrashDir made: <time>-<media id>[-<n>]. */
std::optional<Orphan> parseTrashDir(const std::string& name) {
  const auto parts = split(name, '-');
  if (parts.size() < 2 || parts.size() > 3 || (parts.size() == 3 && !parseDigits(parts[2]))) return std::nullopt;
  const auto id = parseDigits(parts[1]);
  i64 time = 0;
  const char* end = parts[0].data() + parts[0].size();
  const auto read = std::from_chars(parts[0].data(), end, time, 36);
  if (!id || time < 0 || read.ec != std::errc() || read.ptr != end || asciiLower(parts[0]) != parts[0]) return std::nullopt;
  return Orphan{name, time, *id};
}

/**
 * Finish the deletes a killed server had only moved the files for. The rows still say those files are in the
 * library, so the next scan would drop their tags and likes, and "Empty trash" the files. An entry whose file
 * never left the library is cleared away: a copy that was cut short, or what a restore had yet to tidy up.
 */
void finishDeletes() {
  if (!exists(trashDir())) return;
  std::unordered_set<std::string> known;
  for (auto& dir : db().strings("SELECT trashed_path FROM trash")) known.insert(std::move(dir));
  std::vector<Orphan> orphans;
  Claim claims;
  for (const auto& entry : listDir(trashDir())) {
    if (known.contains(entry.name) || busy.contains(entry.name)) continue;
    if (auto orphan = parseTrashDir(entry.name)) {
      claims.add(orphan->dir);
      orphans.push_back(std::move(*orphan));
    }
  }
  int finished = 0;
  for (const auto& [dir, time, mediaId] : orphans) {
    try {
      const auto row = findMedia(mediaId);
      if (!row) continue;
      const std::string trashed = joinPath(trashDir(), dir, basename(row->path)), sidecar = basename(row->path) + ".json";
      if (!exists(row->path)) {
        if (!exists(trashed)) continue;
        Json snap = snapshot(row->id);
        trashCompanions(row->id, row->path, dir, snap);
        if (!snap.contains("sidecar") && exists(joinPath(trashDir(), dir, DERIVED, SIDECAR))) snap["sidecar"] = sidecar;
        recordTrashed({row->id}, {{&*row, dir, std::move(snap)}}, time);
        finished++;
      } else if (!exists(trashed) || isCopyOf(trashed, row->path)) {
        putDerivedBack(row->id, row->path, dir, sidecar);
        removeTree(joinPath(trashDir(), dir));
      }
    } catch (const std::exception& err) {
      logError("[sakuya] could not finish the interrupted delete in " + dir + ": " + err.what());
    }
  }
  if (finished) logInfo("[sakuya] finished deleting " + std::to_string(finished) + " files a stopped server had only moved to the trash");
}

struct Doomed {
  i64 id;
  std::string dir;
  i64 sizeBytes;
};

template <class... Args>
std::vector<Doomed> doomed(const std::string& where, const Args&... args) {
  std::vector<Doomed> out;
  for (auto c = db().query("SELECT id, trashed_path, size_bytes FROM trash" + where, args...); c.next();) out.push_back({c.i(0), c.s(1), c.i(2)});
  return out;
}

/** Folders of the trash, for good. Everyone else gets their turn while a big one goes. */
void removeDirs(const std::vector<std::string>& dirs) {
  Claim claims;
  for (const auto& dir : dirs) claims.add(dir);
  std::string stuck;
  {
    Unlocked deleting;
    for (const auto& dir : dirs)
      if (const std::string path = joinPath(trashDir(), dir); !removeAll(path) && stuck.empty()) stuck = path;
  }
  if (!stuck.empty()) throw std::runtime_error("could not delete " + stuck);
}

Json removeEntries(std::vector<Doomed> entries) {
  std::erase_if(entries, [](const Doomed& e) { return busy.contains(e.dir); });
  std::vector<i64> ids;
  std::vector<std::string> dirs;
  i64 bytes = 0;
  for (auto& entry : entries) {
    ids.push_back(entry.id);
    dirs.push_back(std::move(entry.dir));
    bytes += entry.sizeBytes;
  }
  for (const auto& part : chunked(ids, ID_CHUNK)) db().run("DELETE FROM trash WHERE id IN (" + placeholders(part.size()) + ")", part);
  removeDirs(dirs);
  return {{"ok", true}, {"removed", ids.size()}, {"freedBytes", bytes}};
}

}  // namespace

std::string trashDir() { return joinPath(app().dataDir, "trash"); }

FileMoves& fileMoves() {
  static FileMoves moves;
  return moves;
}

void moveFile(const std::string& from, const std::string& to) {
  const FileMoves moves = fileMoves();
  Unlocked moving;
  if (moves.rename(from, to)) return;
  const auto stat = statFile(from);
  if (!stat) throw std::runtime_error("could not look at " + from);
  const std::string partial = partialPath(to);
  try {
    moves.copy(from, partial);
    setMtimeNs(partial, stat->mtimeNs);
    const auto copied = statFile(partial);
    if (!copied || copied->size != stat->size) throw std::runtime_error("the copy of " + from + " is not complete");
    syncToDisk(partial);
    if (exists(to)) throw std::runtime_error(to + " already exists");
    renameFile(partial, to);
  } catch (...) {
    removeAll(partial);
    throw;
  }
  syncToDisk(dirname(to));
  try {
    moves.remove(from);
  } catch (...) {
    // Only with the original still in place: otherwise this copy is all there is.
    if (lookFor(from) == Presence::There) removeAll(to);
    throw;
  }
}

TrashOutcome trashMedia(const std::vector<MediaRow>& rows, i64 now) {
  std::vector<const MediaRow*> unique;
  std::unordered_set<i64> seen;
  for (const auto& row : rows)
    if (seen.insert(row.id).second) unique.push_back(&row);
  Claim claimed;
  return moveToTrash(unique, now, claimed);
}

std::optional<std::string> trashThumbPath(i64 id) {
  const Entry entry = entryOr404(id);
  if (std::string thumb = joinPath(trashDir(), entry.dir, DERIVED, THUMB); exists(thumb)) return thumb;
  if (std::string file = trashedFile(entry); entry.type == "image" && exists(file)) return file;
  return std::nullopt;
}

Json listTrash() {
  Json items = Json::array();
  i64 bytes = 0;
  for (auto c = db().query("SELECT " ENTRY_COLUMNS ", l.name FROM trash t LEFT JOIN libraries l ON l.id = t.library_id"
                           " ORDER BY t.trashed_at DESC, t.id DESC");
       c.next();) {
    const Entry e = readEntry(c);
    bytes += e.sizeBytes;
    items.push_back({{"id", e.id},
                     {"mediaId", e.mediaId},
                     {"libraryId", e.libraryId},
                     {"libraryName", c.json(9)},
                     {"filename", e.filename},
                     {"type", e.type},
                     {"sizeBytes", e.sizeBytes},
                     {"originalPath", e.originalPath},
                     {"trashedAt", e.trashedAt},
                     {"expiresAt", e.trashedAt + RETENTION_MS}});
  }
  const auto count = items.size();
  return {{"items", std::move(items)}, {"count", count}, {"totalBytes", bytes}, {"retentionDays", TRASH_RETENTION_DAYS}};
}

/**
 * The media row comes back under the same id, so its thumbnail, transcode, tags, like, boards and vetoes all
 * come with it.
 */
Json restoreFromTrash(i64 id) {
  const Entry entry = entryOr404(id);
  if (busy.contains(entry.dir)) throw HttpError(409, "This item is already being restored");
  Claim claim(entry.dir);
  const Json snap = readSnapshot(id);
  if (!db().getInt("SELECT 1 FROM libraries WHERE id = ?", entry.libraryId)) {
    const Json name = snap.value("libraryName", Json());
    throw HttpError(409, "The library " + (name.is_string() && name != "" ? "\"" + name.get<std::string>() + "\" " : "") +
                             "this item belonged to no longer exists");
  }
  const std::string folder = dirname(entry.originalPath);
  if (!exists(folder)) throw HttpError(409, "The folder " + folder + " no longer exists");
  const std::string source = trashedFile(entry);
  if (!exists(source)) throw HttpError(410, "The file is missing from the trash folder");

  const std::string target = freePath(entry.originalPath);
  // Before the move: a server killed right after it finds here where the file went.
  db().run("UPDATE trash SET restoring_to = ? WHERE id = ?", target, id);
  moveFile(source, target);
  return bringBackRow(entry, snap, target);
}

Json deleteFromTrash(i64 id) {
  const Entry entry = entryOr404(id);
  return removeEntries({{entry.id, entry.dir, entry.sizeBytes}});
}

Json emptyTrash() {
  Json result = removeEntries(doomed(""));
  if (!exists(trashDir())) return result;
  // Whatever still has a row was deleted while the others went.
  std::unordered_set<std::string> known;
  for (auto& dir : db().strings("SELECT trashed_path FROM trash")) known.insert(std::move(dir));
  std::vector<std::string> left;
  for (const auto& entry : listDir(trashDir()))
    if (!busy.contains(entry.name) && !known.contains(entry.name)) left.push_back(entry.name);
  removeDirs(left);
  return result;
}

Json purgeTrash(i64 now) { return removeEntries(doomed(" WHERE trashed_at < ?", now - RETENTION_MS)); }

/** At boot, and before each scan: the drive a file was on may only be back by then, and a scan must not get to it first. */
void finishInterrupted() {
  static SharedRuns<bool> runs;
  runs.run(0, [] {
    finishRestores();
    finishDeletes();
    return true;
  });
}

/**
 * Purge on boot and every six hours. The cleanup job purges too, but its schedule is off by default, and a
 * trash that never empties is a disk that slowly fills.
 */
void startTrashPurge() {
  const auto purge = [] {
    background("[sakuya] trash purge failed", [] {
      const i64 removed = purgeTrash()["removed"].get<i64>();
      if (removed)
        logInfo("[sakuya] purged " + std::to_string(removed) + " trash items older than " + std::to_string(TRASH_RETENTION_DAYS) + " days");
    });
  };
  purge();
  setRepeating(PURGE_INTERVAL_MS, purge);
}

}  // namespace sakuya
