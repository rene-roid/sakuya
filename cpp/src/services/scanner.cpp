#include <algorithm>
#include <fstream>
#include <map>

#include "app/config.hpp"
#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/crypto.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "core/unicode.hpp"
#include "lib/phash.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

std::string typeFor(const std::string& ext, bool gifsAreVideos) {
  const std::string lower = asciiLower(ext);
  if (lower == ".gif" && gifsAreVideos) return "video";
  return IMAGE_EXTS.contains(lower) ? "image" : VIDEO_EXTS.contains(lower) ? "video" : "";
}

ProbeResult probeImage(const std::string& path) {
  try {
    const ImageInfo info = imageInfo(path);
    return {info.width, info.height, std::nullopt, "", ""};
  } catch (const ImageError&) {
    // libvips has no BMP reader; ffmpeg does. ffprobe also "opens" garbage, but finds no size in it.
    ProbeResult probe;
    try {
      probe = probeVideo(path);
    } catch (const std::exception&) {
    }
    if (!probe.width.value_or(0)) throw;
    probe.durationSeconds.reset();
    return probe;
  }
}

/** Size and first 4 MB: enough to tell that a file has changed. */
std::string hashFile(const std::string& path, i64 size) {
  const std::string start = std::to_string(size);
  const auto length = std::size_t(std::min<i64>(size, 4 << 20));
  std::string data(start.size() + length, '\0');
  data.replace(0, start.size(), start);
  std::ifstream in(P(path), std::ios::binary);
  in.read(data.data() + start.size(), std::streamsize(length));
  // A drive that fails halfway must not pass for a file with other contents.
  if (!in.is_open() || in.bad()) throw std::runtime_error("could not read " + path);
  data.resize(start.size() + std::size_t(in.gcount()));
  return sha1Hex(data);
}

/** Media files into `out`, and every .json file into `json` to find sidecars in. */
void walk(const std::string& dir, bool gifsAreVideos, std::vector<std::string>& out, std::unordered_set<std::string>& json) {
  std::vector<DirEntry> entries;
  try {
    entries = listDir(dir);
  } catch (const std::exception&) {
    return;
  }
  for (const auto& entry : entries) {
    if (entry.name[0] == '.') continue;
    std::string full = joinPath(dir, entry.name);
    if (entry.isDir) {
      walk(full, gifsAreVideos, out, json);
      continue;
    }
    if (!entry.isFile) continue;
    const std::string ext = lowerExt(entry.name);
    if (ext == ".json") json.insert(std::move(full));
    else if (ext == ".zip") {
      if (auto gif = tryConvertUgoiraZip(full)) out.push_back(std::move(*gif));
    } else if (!typeFor(ext, gifsAreVideos).empty() && (ext != ".ts" || isTransportStream(full))) {
      out.push_back(std::move(full));
    }
  }
}

/**
 * Whether `filePath` still has an owner: an attached folder of the library, or for an upload the library
 * itself. A scan or upload can outlive either, and would write rows back for what was just removed.
 */
bool ownerExists(const std::string& filePath, i64 libraryId, const std::string& source) {
  if (source == "upload") return db().getInt("SELECT 1 FROM libraries WHERE id = ?", libraryId).has_value();
  for (const auto& folder : db().strings("SELECT path FROM folders WHERE library_id = ?", libraryId))
    if (isUnder(filePath, folder)) return true;
  return false;
}

/**
 * The row a new file already has when it was renamed or moved on disk: same library, same content, and
 * nothing left at the old path. As a new item it would lose its likes, tags, boards and history to the prune
 * at the end of the scan.
 */
std::optional<MediaRow> movedFrom(i64 libraryId, const std::string& contentHash, i64 size, const std::string& type) {
  for (auto& row : mediaWhere("content_hash = ? AND library_id = ? AND size_bytes = ? AND type = ? AND source = 'folder'",
                              {contentHash, libraryId, size, type}))
    if (lookFor(row.path) == Presence::Gone) return std::move(row);
  return std::nullopt;
}

Value nullable(const auto& value) { return value ? Value(*value) : Value(nullptr); }

/** What a scan learned about the devices the library's files are on. */
class SeenFiles {
 public:
  using Device = std::optional<u64>;

  /** A file of an existing row, with its id at the last scan and now. */
  void add(i64 rowId, const std::optional<std::string>& before, const std::string& now) {
    const Device from = deviceIn(before), to = deviceIn(now);
    const auto [it, isNew] = earliest_.emplace(to, rowId);
    if (!isNew) it->second = std::min(it->second, rowId);
    if (from == to) return;
    moved_[{from, to}]++;
    if (before && inodeOf(*before) == inodeOf(now)) renumbered_.insert({from, to});
  }

  /**
   * Whether `missing` files last seen on `from`, whose folder is on `to` now, were deleted. They were if it is
   * the same device, or the same one under a new number (its files kept their inodes), or if most of the files
   * are there too: a library moved to another drive. Otherwise their drive is away.
   */
  bool deleted(Device from, u64 to, i64 missing) const {
    const Move move{from, to};
    const auto moved = moved_.find(move);
    return from == to || renumbered_.contains(move) || (moved == moved_.end() ? 0 : moved->second) >= (from ? missing : 1);
  }

  /** Whether the library had files on `device` before it had this one. */
  bool hadFilesOn(u64 device, i64 rowId) const {
    const auto it = earliest_.find(device);
    return it != earliest_.end() && it->second < rowId;
  }

 private:
  using Move = std::pair<Device, Device>;
  static std::string_view inodeOf(std::string_view fileId) { return fileId.substr(fileId.find(':') + 1); }
  std::map<Move, i64> moved_;
  std::set<Move> renumbered_;
  /** The earliest row found on each device: how long the library has had files there. */
  std::map<Device, i64> earliest_;
};

/** Paths without repeats, in the order they came. */
struct PathList {
  std::vector<std::string> all;
  std::unordered_set<std::string> seen;
  void add(const std::string& path) {
    if (seen.insert(path).second) all.push_back(path);
  }
};

struct PruneResult {
  std::size_t removed = 0, withheld = 0;
  std::vector<std::string> unmounted;
};

/**
 * Drop rows for files under `rootPath` that no longer exist. `walked` is every file this scan found, so only
 * the rest cost a look at the disk.
 *
 * `rootHasFiles` is whether any media was found under the root. When there was none and every indexed file
 * there is missing too, an unmounted drive, a missing Docker volume or a server started with other paths is
 * likelier than someone deleting a whole folder. Pruning would then erase every item's tags, likes and
 * history with nothing to restore them from, so those rows are withheld and the folder is flagged. One that
 * really was emptied can be detached from its library, which removes its rows.
 *
 * The same goes for a drive mounted somewhere inside the root (`unmountedFolder`), and for files whose folder
 * is on another device than they were (`SeenFiles`): a download saved into the folder of an unmounted drive
 * leaves it with files, just not the ones that were there. Once the drive is back, that download is the one
 * missing: it is hidden under the drive, and goes.
 *
 * Rows under `nestedRoots`, deeper folders of the same library, belong to those, so an unmounted inner folder
 * gets its own guard instead of being pruned through the outer one.
 */
PruneResult pruneMissing(i64 libraryId, const std::string& rootPath, const std::vector<std::string>& nestedRoots, bool rootHasFiles,
                         const std::unordered_set<std::string_view>& walked, const SeenFiles& seenFiles) {
  struct Row {
    i64 id;
    std::string path;
    std::optional<i64> indexedAt;
    std::optional<std::string> fileId;
  };
  std::vector<Row> missing;
  std::size_t rows = 0;
  for (auto c = db().query("SELECT id, path, indexed_at, file_id FROM media WHERE library_id = ? AND source = 'folder'", libraryId); c.next();) {
    const auto path = c.sv(1);
    if (!isUnder(path, rootPath) || std::any_of(nestedRoots.begin(), nestedRoots.end(), [&](const auto& n) { return isUnder(path, n); })) continue;
    rows++;
    if (!walked.contains(path)) missing.push_back({c.i(0), c.s(1), c.oi(2), c.os(3)});
  }

  PruneResult result;
  std::vector<i64> removed;
  {
    Unlocked looking;
    // One the server can't look at says nothing either way.
    std::erase_if(missing, [](const Row& row) { return lookFor(row.path) != Presence::Gone; });

    // Asked only now that the list is complete: a drive that left while it was made shows up here.
    PathList unmounted;
    EmptyFolders seen;
    struct File {
      const Row* row;
      std::string dir;
    };
    struct Group {
      std::optional<u64> from;
      u64 to;
      std::vector<File> files;
    };
    std::vector<Group> groups;
    for (const auto& row : missing) {
      const auto dir = nearestFolder(row.path, rootPath);
      const auto to = dir ? deviceOf(*dir) : std::nullopt;
      if (!to) {
        unmounted.add(rootPath);
        continue;
      }
      if (const auto mountPoint = unmountedFolder(row.path, row.indexedAt, rootPath, &seen)) {
        unmounted.add(*mountPoint);
        continue;
      }
      const auto from = deviceIn(row.fileId);
      auto group = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.from == from && g.to == *to; });
      if (group == groups.end()) group = groups.insert(group, {from, *to, {}});
      group->files.push_back({&row, *dir});
    }
    std::vector<const Row*> gone;
    for (const auto& [from, to, files] : groups) {
      const bool deleted = seenFiles.deleted(from, to, i64(files.size()));
      for (const auto& [row, dir] : files) {
        if (deleted || (seenFiles.hadFilesOn(to, row->id) && hiddenUnderMount(dir, from))) gone.push_back(row);
        else unmounted.add(dir);
      }
    }
    if (!gone.empty() && !rootHasFiles && missing.size() == rows) return {0, missing.size(), {rootPath}};
    // Looked at once more: a drive that came back in the meantime has its files again.
    for (const Row* row : gone)
      if (lookFor(row->path) == Presence::Gone) removed.push_back(row->id);
    result = {removed.size(), missing.size() - gone.size(), std::move(unmounted.all)};
  }
  removeMediaRows(removed);
  return result;
}

struct Known {
  i64 id;
  std::optional<i64> mtime;
  i64 size;
  std::optional<std::string> fileId;
};

std::string runScan(JobHandle& job, i64 libraryId) {
  finishInterrupted();
  struct Folder {
    i64 id;
    std::string path;
  };
  std::vector<Folder> folders;
  for (auto c = db().query("SELECT id, path FROM folders WHERE library_id = ?", libraryId); c.next();) folders.push_back({c.i(0), c.s(1)});
  int indexed = 0, skipped = 0, badSidecars = 0;
  std::unordered_set<i64> sidecarTags;
  for (const auto& folder : folders) db().run("UPDATE folders SET status = 'scanning' WHERE id = ?", folder.id);

  // Every folder is walked, nested ones too: the outer walk skips dot-folders and links, so it may never reach
  // them. The set drops the files both walks found.
  std::vector<std::string> found;
  std::unordered_set<std::string> jsonFiles;
  std::unordered_set<std::string_view> walked;
  std::vector<const std::string*> files;
  {
    const bool gifs = gifsAsVideos();
    Unlocked walking;
    for (const auto& folder : folders) walk(folder.path, gifs, found, jsonFiles);
    for (const auto& file : found)
      if (walked.insert(file).second) files.push_back(&file);
  }
  job.update({.total = i64(files.size()), .log = "Found " + std::to_string(files.size()) + " files, indexing…"});

  // Read once up front, so a rescan costs one look per unchanged file instead of a query each.
  std::unordered_map<std::string, Known> known;
  for (auto c = db().query("SELECT path, id, mtime, size_bytes, file_id FROM media WHERE library_id = ?", libraryId); c.next();)
    known.emplace(c.s(0), Known{c.i(1), c.oi(2), c.i(3), c.os(4)});
  SeenFiles seenFiles;
  FolderDevices folderDevices;
  std::vector<std::pair<std::string, i64>> newIds;
  const auto unchanged = [&](const std::string& file, const Known& row) {
    std::optional<FileStat> stat;
    std::optional<std::string> fileId;
    {
      Unlocked looking;
      stat = statFile(file);
      if (stat) fileId = fileIdOf(file, *stat, &folderDevices);
    }
    if (!stat) return false;
    const bool same = row.mtime == stat->roundedMtime() && row.size == stat->size;
    if (fileId) seenFiles.add(row.id, row.fileId, *fileId);
    if (fileId && fileId != row.fileId && same) newIds.emplace_back(*fileId, row.id);  // indexFile writes a changed one's
    return same;
  };

  // Files are indexed side by side, so whichever finishes first is inserted first. A time taken when a file's
  // turn starts keeps "Recent" in the order the folder listed them.
  i64 lastAdded = 0;
  const int errors = eachWithProgress(
      job, files.size(),
      [](std::size_t done, std::size_t total) { return "Indexing " + std::to_string(done) + "/" + std::to_string(total) + " files…"; },
      [&](std::size_t i) { return "index failed for " + *files[i] + ":"; },
      [&](std::size_t i) {
        const std::string& file = *files[i];
        const auto row = known.find(file);
        if (row == known.end()) lastAdded = std::max(lastAdded + 1, nowMs());
        const i64 addedAt = lastAdded;
        const bool same = row != known.end() && unchanged(file, row->second);
        (!same && indexFile(file, libraryId, "folder", addedAt) ? indexed : skipped)++;
        // Also for unchanged files: a sidecar can appear or change next to a file indexed earlier.
        const auto sidecar = sidecarFor(file, jsonFiles);
        if (sidecar && !syncSidecar(file, *sidecar, sidecarTags)) badSidecars++;
      },
      fileWorkers());
  refreshUsageCounts({sidecarTags.begin(), sidecarTags.end()});
  for (const auto& part : chunked(newIds, ID_CHUNK)) {
    db().transaction([&] {
      for (const auto& [fileId, id] : part) db().run("UPDATE media SET file_id = ? WHERE id = ?", fileId, id);
    });
    yieldLock();
  }

  std::vector<std::string> unreachable;
  std::size_t withheld = 0, pruned = 0;
  for (const auto& folder : folders) {
    std::vector<std::string> nested;
    for (const auto& other : folders)
      if (other.path != folder.path && isUnder(other.path, folder.path)) nested.push_back(other.path);
    const bool rootHasFiles = std::any_of(files.begin(), files.end(), [&](const std::string* file) {
      return isUnder(*file, folder.path) && std::none_of(nested.begin(), nested.end(), [&](const auto& n) { return isUnder(*file, n); });
    });
    const PruneResult result = pruneMissing(libraryId, folder.path, nested, rootHasFiles, walked, seenFiles);
    pruned += result.removed;
    withheld += result.withheld;
    unreachable.insert(unreachable.end(), result.unmounted.begin(), result.unmounted.end());
    db().run("UPDATE folders SET status = ? WHERE id = ?", errors > 0 || result.withheld ? "error" : "indexed", folder.id);
  }

  dispatchAfterScan(libraryId);

  const std::string summary = std::to_string(indexed) + " indexed, " + std::to_string(skipped) + " unchanged, " + std::to_string(pruned) + " removed" +
                              (errors ? ", " + std::to_string(errors) + " errors" : "") +
                              (badSidecars ? ", " + std::to_string(badSidecars) + " unreadable metadata files" : "");
  // Thrown, so the job ends as an error and the page says so, rather than a quiet "done".
  if (!unreachable.empty())
    throw std::runtime_error(summary + ". Kept " + std::to_string(withheld) + " items: their files under " + join(unreachable, ", ") +
                             " are missing, which looks like an unmounted drive or wrong path rather than deleted files. "
                             "If they really are gone, delete them here or remove the folder from the library.");
  return "Completed. " + summary + ".";
}

}  // namespace

ProbeResult probeVideo(const std::string& filePath) {
  std::vector<std::string> args = localOnly();
  args.insert(args.end(), {"-v", "error", "-print_format", "json", "-show_format", "-show_streams", filePath});
  const Json data = Json::parse(validUtf8(run(ffprobePath(), args)));
  ProbeResult out;
  std::optional<std::string> duration;
  bool haveVideo = false, haveAudio = false;
  for (const auto& stream : data.value("streams", Json::array())) {
    const std::string kind = stream.value("codec_type", "");
    if (kind == "video" && !haveVideo) {
      haveVideo = true;
      if (stream.contains("width")) out.width = stream["width"].get<i64>();
      if (stream.contains("height")) out.height = stream["height"].get<i64>();
      out.videoCodec = stream.value("codec_name", "");
      if (stream.contains("duration")) duration = stream["duration"].get<std::string>();
    } else if (kind == "audio" && !haveAudio) {
      haveAudio = true;
      out.audioCodec = stream.value("codec_name", "");
    }
  }
  if (const Json format = data.value("format", Json::object()); format.contains("duration")) duration = format["duration"].get<std::string>();
  if (duration) out.durationSeconds = parseNumber(*duration);
  return out;
}

std::string mediaTypeForExt(const std::string& ext) { return typeFor(ext, gifsAsVideos()); }

/** A recording is 188-byte packets that each start with 0x47. Wallpaper Engine's folders are full of TypeScript. */
bool isTransportStream(const std::string& filePath) {
  try {
    const std::string head = readHead(filePath, 189);
    return head.size() == 189 && head[0] == 0x47 && head[188] == 0x47;
  } catch (const std::exception&) {
    return false;
  }
}

std::optional<i64> indexFile(const std::string& filePath, i64 libraryId, const std::string& source, i64 createdAt) {
  const std::string type = mediaTypeForExt(extname(filePath));
  if (type.empty()) return std::nullopt;
  std::optional<FileStat> stat;
  {
    Unlocked looking;
    std::string why;
    stat = statFile(filePath);
    // Gone since the scan listed the folder: most often a download that is still being written there.
    if (!stat && lookFor(filePath, &why) == Presence::Gone) return std::nullopt;
    if (!stat) throw std::runtime_error(why.empty() ? "could not look at " + filePath : why);
  }
  const auto rowAtPath = [&]() -> std::optional<MediaRow> {
    auto rows = mediaWhere("path = ?", {filePath});
    return rows.empty() ? std::nullopt : std::optional(std::move(rows[0]));
  };
  if (const auto row = rowAtPath(); row && row->mtime == stat->roundedMtime() && row->sizeBytes == stat->size) return std::nullopt;

  std::string contentHash;
  std::optional<std::string> fileId;
  {
    Unlocked reading;
    contentHash = hashFile(filePath, stat->size);
    if (source == "folder") fileId = fileIdOf(filePath, *stat);
  }
  auto existing = rowAtPath();
  if (!existing && source == "folder") existing = movedFrom(libraryId, contentHash, stat->size, type);
  if (existing && existing->contentHash == contentHash &&
      db().getInt("SELECT 1 FROM media WHERE id = ? AND thumbnail_path != ''", existing->id)) {
    db().run("UPDATE media SET path = ?, filename = ?, mtime = ?, size_bytes = ?, file_id = ? WHERE id = ?", filePath, basename(filePath),
             stat->roundedMtime(), stat->size, fileId, existing->id);
    return std::nullopt;
  }

  ProbeResult probe;
  {
    Unlocked reading;
    probe = type == "video" ? probeVideo(filePath) : probeImage(filePath);
  }
  // After the last wait, so nothing can be removed between the check and the write.
  if (!ownerExists(filePath, libraryId, source)) return std::nullopt;
  if (existing && !db().getInt("SELECT 1 FROM media WHERE id = ?", existing->id)) return std::nullopt;

  const Values values = {libraryId,          source,       filePath,   basename(filePath),
                         type,               nullable(probe.width), nullable(probe.height), stat->size,
                         nullable(probe.durationSeconds), contentHash, stat->roundedMtime(), nowMs(),
                         nullable(fileId)};
  i64 mediaId = 0;
  if (existing) {
    mediaId = existing->id;
    // The contents changed under the same path: AI tags and any transcode describe the old ones, so clear the
    // marks that make the follow-up jobs skip it.
    const bool changed = existing->contentHash != contentHash;
    db().run(std::string("UPDATE media SET library_id = ?, source = ?, path = ?, filename = ?, type = ?, width = ?, height = ?, size_bytes = ?,"
                         " duration_seconds = ?, content_hash = ?, mtime = ?, indexed_at = ?, file_id = ?") +
                 (changed ? ", tagged_at = NULL, transcoded_at = NULL, sprite_frames = NULL, sprite_at = NULL" : "") + " WHERE id = ?",
             values, mediaId);
    if (changed) {
      // Characters and the search embedding were read off the old picture too. Without these rows the
      // follow-up jobs look at the new one.
      for (const char* table : {"character_scans", "character_detections", "media_embeddings"})
        db().run(std::string("DELETE FROM ") + table + " WHERE media_id = ?", mediaId);
      const std::string crops = characterCropDirFor(mediaId), transcode = transcodePathFor(mediaId);
      Unlocked deleting;
      removeAll(crops);
      removeAll(transcode);
      removeSprite(mediaId);
    }
  } else {
    db().run("INSERT INTO media (library_id, source, path, filename, type, width, height, size_bytes, duration_seconds, content_hash, mtime,"
             " indexed_at, file_id, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
             values, createdAt);
    mediaId = db().lastId();
  }

  try {
    generateThumbnail(filePath, mediaId, type, probe.durationSeconds);
  } catch (const std::exception& err) {
    logError("thumbnail failed for " + filePath + ": " + err.what());
  }
  if (type == "image") {
    try {
      const std::string hash = imageHash(filePath, mediaId);
      db().run("UPDATE media SET perceptual_hash = ?, " PHASH_BANDS_SET " WHERE id = ?", hash, phashBands(hash), mediaId);
    } catch (const std::exception& err) {
      logError("perceptual hash failed for " + filePath + ": " + err.what());
    }
  }
  return mediaId;
}

/** Turning "GIFs as videos" on or off only decides about files indexed later; this brings the rest in line. */
Json enqueueGifReclassifyJob(bool toVideo) {
  return enqueueJob("reclassify-gifs", toVideo ? "Reclassify GIFs as videos" : "Reclassify GIFs as images", [toVideo](JobHandle& job) {
    std::vector<std::pair<i64, std::string>> rows;
    for (auto c = db().query("SELECT id, path FROM media WHERE type = ? AND lower(path) LIKE '%.gif'", toVideo ? "image" : "video"); c.next();)
      rows.emplace_back(c.i(0), c.s(1));
    job.update({.total = i64(rows.size()), .log = "Reclassifying " + std::to_string(rows.size()) + " GIFs…"});
    const int errors = eachWithProgress(
        job, rows.size(),
        [](std::size_t done, std::size_t total) { return "Reclassified " + std::to_string(done) + "/" + std::to_string(total) + "…"; },
        [&](std::size_t i) { return "gif reclassify failed for " + rows[i].second + ":"; },
        [&](std::size_t i) {
          const auto& [id, path] = rows[i];
          std::optional<double> duration;
          std::optional<std::string> hash;
          if (toVideo) {
            duration = probeVideo(path).durationSeconds;
          } else {
            try {
              hash = imageHash(path, id);
            } catch (const std::exception&) {
            }
          }
          db().run("UPDATE media SET type = ?, duration_seconds = ?, perceptual_hash = ?, " PHASH_BANDS_SET " WHERE id = ?",
                   toVideo ? "video" : "image", duration, hash, phashBands(hash.value_or("")), id);
        });
    return "Completed. " + std::to_string(i64(rows.size()) - errors) + " reclassified" + (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
  });
}

Json enqueueScanJob(i64 libraryId) {
  const auto name = db().getText("SELECT name FROM libraries WHERE id = ?", libraryId);
  if (!name) throw HttpError(404, "Library not found");
  return enqueueJob("scan", "Scan: " + *name, [libraryId](JobHandle& job) { return runScan(job, libraryId); }, libraryId,
                    "scan:" + std::to_string(libraryId));
}

}  // namespace sakuya
