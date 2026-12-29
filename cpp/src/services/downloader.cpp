#include <algorithm>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "core/unicode.hpp"
#include "services/downloads.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

#define BATCH_COLUMNS \
  "id, library_id AS libraryId, folder_path AS folderPath, extra_args AS extraArgs, cookie_file_id AS cookieFileId, created_at AS createdAt"
#define ITEM_COLUMNS                                                                                                                   \
  "id, batch_id AS batchId, url, status, files_downloaded AS filesDownloaded, pid, error_message AS errorMessage, created_at AS createdAt," \
  " updated_at AS updatedAt"

struct Running {
  std::shared_ptr<Child> child;
  /** Stopped on purpose: the item has its new status already. */
  enum { No, Pause, Skip } stopped = No;
};

struct Queue {
  std::deque<i64> waiting;
  std::map<i64, std::shared_ptr<Running>> programs;
  int running = 0;
};
Queue& queue() {
  static Queue& q = *new Queue;
  return q;
}

struct Item {
  i64 batchId;
  std::string url;
  std::string status;
};
std::optional<Item> findItem(i64 id) {
  Cursor c = db().query("SELECT batch_id, url, status FROM download_items WHERE id = ?", id);
  return c.next() ? std::optional(Item{c.i(0), c.s(1), c.s(2)}) : std::nullopt;
}
Item itemOr404(i64 id) {
  auto item = findItem(id);
  if (!item) throw HttpError(404, "Item not found");
  return std::move(*item);
}

/** `set` is the rest of an UPDATE, "status = ?, pid = NULL". */
template <class... Args>
void patchItem(i64 id, const std::string& set, const Args&... args) {
  db().run("UPDATE download_items SET " + set + ", updated_at = ? WHERE id = ?", args..., nowMs(), id);
  if (downloadItemEvents().empty()) return;
  if (const Json row = db().rowOrNull("SELECT " ITEM_COLUMNS " FROM download_items WHERE id = ?", id); !row.is_null()) downloadItemEvents().emit(row);
}

void appendLog(i64 itemId, const std::string& line) {
  const std::string text = validUtf8(line);
  const i64 now = nowMs();
  // Not for an item that was removed: its program may still print a line or two while it stops.
  if (!db().run("INSERT INTO download_logs (item_id, line, created_at) SELECT id, ?, ? FROM download_items WHERE id = ?", text, now, itemId)) return;
  downloadLogEvents().emit({{"id", db().lastId()}, {"itemId", itemId}, {"line", text}, {"createdAt", now}});
}

/** gallery-dl prints the path of each file it saved. */
void onOutput(i64 itemId, const std::string& folder, const std::string& line) {
  if (trim(line).empty()) return;
  appendLog(itemId, line);
  const std::string path = resolvePath(line, folder);
  if (!isUnder(path, folder)) return;
  {
    Unlocked looking;
    if (!isFile(path)) return;
  }
  // A redo writes over files the item already lists; and the item may have been removed just now.
  if (!findItem(itemId) || db().getInt("SELECT 1 FROM download_files WHERE item_id = ? AND path = ?", itemId, path)) return;
  db().run("INSERT INTO download_files (item_id, path) VALUES (?, ?)", itemId, path);
  patchItem(itemId, "files_downloaded = files_downloaded + 1");
}

/** Once nothing of a batch is left to download, its library is scanned. */
void maybeCompleteBatch(i64 batchId) {
  const auto library = db().getInt("SELECT library_id FROM download_batches WHERE id = ?", batchId);
  if (!library || !db().getInt("SELECT 1 FROM download_items WHERE batch_id = ? LIMIT 1", batchId) ||
      db().getInt("SELECT 1 FROM download_items WHERE batch_id = ? AND status NOT IN ('done', 'error', 'skipped') LIMIT 1", batchId))
    return;
  try {
    enqueueScanJob(*library);
  } catch (const std::exception& err) {
    // The library was deleted while the batch was downloading into it.
    logError("[downloader] post-batch scan for library " + std::to_string(*library) + " failed: " + err.what());
  }
}

/** The program per configured path, so that a batch doesn't run `gallery-dl --version` for every item. */
struct Lookup {
  std::string setting;
  bool done = false;
  std::optional<std::string> path;
};
std::optional<std::string> locateGalleryDl() {
  static std::shared_ptr<Lookup> latest;
  static Signal& finished = *new Signal;
  const std::string setting = getSetting("gallery_dl_path");
  if (latest && latest->setting == setting) {
    const auto lookup = latest;
    finished.wait([&] { return lookup->done; });
    return lookup->path;
  }
  const auto lookup = latest = std::make_shared<Lookup>(Lookup{.setting = setting});
  Finally tell([&] {
    lookup->done = true;
    // A miss isn't remembered, so installing gallery-dl is picked up by the next item.
    if (!lookup->path && latest == lookup) latest = nullptr;
    finished.notifyAll();
  });
  lookup->path = detectGalleryDl().path;
  return lookup->path;
}

void download(i64 id) {
  const auto item = findItem(id);
  if (!item || item->status != "queued") return;
  struct {
    std::string folder;
    std::optional<std::string> extraArgs;
    std::optional<i64> cookie;
  } batch;
  {
    Cursor c = db().query("SELECT folder_path, extra_args, cookie_file_id FROM download_batches WHERE id = ?", item->batchId);
    if (!c.next()) return;
    batch = {c.s(0), c.os(1), c.oi(2)};
  }

  const auto program = locateGalleryDl();
  // Paused, skipped or removed while gallery-dl was being located.
  if (const auto now = findItem(id); !now || now->status != "queued") return;
  if (!program) {
    patchItem(id, "status = 'error', error_message = ?", "gallery-dl is not installed");
    return maybeCompleteBatch(item->batchId);
  }

  std::vector<std::string> args = {item->url, "-d", batch.folder};
  if (batch.cookie)
    if (const auto path = db().getText("SELECT stored_path FROM download_cookies WHERE id = ?", *batch.cookie)) args.insert(args.end(), {"--cookies", *path});
  // A <file>.json sidecar per download: the scan reads the site's tags, artist and post URL from it.
  args.insert(args.end(), {"--ugoira", "gif", "--write-metadata"});
  for (auto& arg : parseShellArgs(batch.extraArgs.value_or(""))) args.push_back(std::move(arg));

  SpawnOptions options{.cwd = batch.folder};
  // Its "--ugoira gif" step runs "ffmpeg", which has to find ours where the system has none.
  if (isAbsolute(ffmpegPath())) options.env["PATH"] = dirname(ffmpegPath()) + PATH_LIST_SEP + getEnv("PATH").value_or("");

  patchItem(id, "status = 'running'");
  const auto mine = std::make_shared<Running>(Running{Child::spawn(*program, args, options)});
  queue().programs[id] = mine;
  patchItem(id, "pid = ?", mine->child->pid());

  std::string lastError;
  const std::string folder = resolvePath(batch.folder);
  const auto readLines = [](auto read, const std::function<void(const std::string&)>& onLine) {
    LineReader lines([&](const std::string& line) {
      try {
        onLine(line);
      } catch (const std::exception& err) {
        // Read on: with nobody reading its output the program would wait forever.
        logError(std::string("[downloader] ") + err.what());
      }
    });
    for (std::string piece; !(piece = read()).empty();) lines.feed(piece);
    lines.end();
  };
  inParallel({[&] { readLines([&] { return mine->child->readOut(); }, [&](const std::string& line) { onOutput(id, folder, line); }); },
              [&] {
                readLines([&] { return mine->child->readErr(); }, [&](const std::string& line) {
                  if (trim(line).empty()) return;
                  lastError = validUtf8(trim(line));
                  appendLog(id, line);
                });
              }});
  const int code = mine->child->wait();

  // A paused program can end after the item was resumed: the item belongs to the new one now.
  auto& programs = queue().programs;
  if (const auto it = programs.find(id); it != programs.end()) {
    if (it->second != mine) return;
    programs.erase(it);
  }
  if (mine->stopped) patchItem(id, "pid = NULL");
  else if (code == 0) patchItem(id, "status = 'done', pid = NULL");
  else
    patchItem(id, "status = 'error', pid = NULL, error_message = ?",
              lastError.empty() ? "exited with code " + (code < 0 ? "null" : std::to_string(code)) : lastError);
  if (mine->stopped != Running::Pause) maybeCompleteBatch(item->batchId);
}

void pump() {
  Queue& q = queue();
  while (q.running < downloaderConcurrency() && !q.waiting.empty()) {
    const i64 id = q.waiting.front();
    q.waiting.pop_front();
    q.running++;
    background("downloader", [id] {
      Finally next([] {
        queue().running--;
        pump();
      });
      try {
        download(id);
      } catch (const std::exception& err) {
        // An argument the system refuses, such as a pasted data: URL, or a program that won't start.
        logError("[downloader] item " + std::to_string(id) + " could not start: " + err.what());
        const auto item = findItem(id);
        if (!item) return;
        patchItem(id, "status = 'error', pid = NULL, error_message = ?", err.what());
        maybeCompleteBatch(item->batchId);
      }
    });
  }
}

void requeue(i64 id) {
  patchItem(id, "status = 'queued', error_message = NULL");
  queue().waiting.push_back(id);
  pump();
}

/** Stops the item's program, if it has one, and gives the item its new status. */
void stopProgram(i64 id, decltype(Running::stopped) why, const char* status) {
  const auto it = queue().programs.find(id);
  if (it == queue().programs.end()) return;
  it->second->stopped = why;
  patchItem(id, "status = ?", status);
  it->second->child->kill();
}

void removeEmptyDirsUpTo(const std::string& from, const std::string& stopAt) {
  const std::string stop = resolvePath(stopAt);
  for (std::string dir = resolvePath(from); dir != stop && isUnder(dir, stop); dir = dirname(dir)) {
    std::error_code ec;
    // Refuses one that isn't empty.
    if (!std::filesystem::remove(P(dir), ec)) return;
  }
}

/** Delete what an item downloaded, `{ deleted, failed }`. */
Json deleteFilesOf(i64 id, i64 batchId) {
  const auto files = db().strings("SELECT path FROM download_files WHERE item_id = ?", id);
  const auto folder = db().getText("SELECT folder_path FROM download_batches WHERE id = ?", batchId);
  // The scan after the batch has most of these in the library already; those go to the trash like any other
  // delete. Found by path and not by scanning again: a scan that finds the folder empty keeps its rows,
  // taking it for a drive that isn't mounted, and deleting a whole batch empties the folder.
  std::vector<MediaRow> indexed;
  for (const auto& part : chunked(files, ID_CHUNK))
    for (auto& row : mediaWhere("path IN (" + placeholders(part.size()) + ")", Values(part.begin(), part.end()))) indexed.push_back(std::move(row));
  TrashOutcome outcome = trashMedia(indexed);

  std::unordered_set<i64> kept;
  for (const auto& f : outcome.failed) kept.insert(f["id"].get<i64>());
  std::unordered_map<std::string, i64> byPath;
  for (const auto& m : indexed) byPath[m.path] = m.id;
  Unlocked deleting;
  // A folder a file went to the trash from stays, even empty, so restoring it has somewhere to go.
  std::set<std::string> trashedFrom, parents;
  for (const auto& file : files) {
    const auto media = byPath.find(file);
    if (media != byPath.end() && kept.contains(media->second)) continue;
    if (media == byPath.end()) removeFile(file);
    else trashedFrom.insert(dirname(file));
    // The trash took the sidecars of the files it moved; what is left belongs to the others.
    if (const auto sidecar = sidecarOnDisk(file)) removeFile(*sidecar);
    parents.insert(dirname(file));
  }
  if (folder)
    for (const auto& dir : parents)
      if (!trashedFrom.contains(dir)) removeEmptyDirsUpTo(dir, *folder);
  return {{"deleted", outcome.removed.size()}, {"failed", std::move(outcome.failed)}};
}

}  // namespace

Events<Json>& downloadItemEvents() {
  static auto& events = *new Events<Json>;
  return events;
}
Events<Json>& downloadBatchEvents() {
  static auto& events = *new Events<Json>;
  return events;
}
Events<Json>& downloadLogEvents() {
  static auto& events = *new Events<Json>;
  return events;
}
Events<Json>& downloadRemovedEvents() {
  static auto& events = *new Events<Json>;
  return events;
}

std::vector<std::string> parseShellArgs(std::string_view input) {
  std::vector<std::string> args;
  std::optional<std::string> word;
  char quote = 0;
  const std::string text = validUtf8(input);
  eachChar(text, [&](char32_t c, std::string_view bytes) {
    if (quote) {
      if (c == char32_t(quote)) quote = 0;
      else *word += bytes;
    } else if (c == '"' || c == '\'') {
      quote = static_cast<char>(c);
      if (!word) word = "";
    } else if (isSpace(c)) {
      if (word) args.push_back(std::move(*word));
      word.reset();
    } else {
      if (!word) word = "";
      *word += bytes;
    }
  });
  if (word) args.push_back(std::move(*word));
  return args;
}

Json enqueueDownloads(const NewDownloads& batch) {
  const i64 now = nowMs();
  i64 id = 0;
  std::vector<i64> items;
  db().transaction([&] {
    db().run("INSERT INTO download_batches (library_id, folder_path, extra_args, cookie_file_id, created_at) VALUES (?, ?, ?, ?, ?)",
             batch.libraryId, batch.folderPath, batch.extraArgs, batch.cookieFileId, now);
    id = db().lastId();
    for (const auto& url : batch.urls) {
      db().run("INSERT INTO download_items (batch_id, url, status, created_at, updated_at) VALUES (?, ?, 'queued', ?, ?)", id, url, now, now);
      items.push_back(db().lastId());
    }
  });
  for (const i64 item : items) queue().waiting.push_back(item);
  Json out = db().rowOrNull("SELECT " BATCH_COLUMNS " FROM download_batches WHERE id = ?", id);
  out["items"] = db().rows("SELECT " ITEM_COLUMNS " FROM download_items WHERE batch_id = ? ORDER BY id", id);
  downloadBatchEvents().emit(out);
  // The items start once this thread lets go of the lock.
  pump();
  return out;
}

Json listDownloads() {
  Json batches = db().rows("SELECT " BATCH_COLUMNS " FROM download_batches ORDER BY created_at DESC, id");
  std::unordered_map<i64, Json*> itemsOf;
  for (auto& batch : batches) {
    batch["items"] = Json::array();
    itemsOf[batch["id"].get<i64>()] = &batch["items"];
  }
  for (Cursor c = db().query("SELECT " ITEM_COLUMNS " FROM download_items ORDER BY id"); c.next();)
    if (const auto it = itemsOf.find(c.i(1)); it != itemsOf.end()) it->second->push_back(c.row());
  return batches;
}

Json downloadLogs(i64 itemId, i64 afterId) {
  return db().rows("SELECT id, item_id AS itemId, line, created_at AS createdAt FROM download_logs WHERE item_id = ? AND id > ? ORDER BY id", itemId, afterId);
}

void pauseDownload(i64 id) {
  const Item item = itemOr404(id);
  if (item.status == "queued") {
    std::erase(queue().waiting, id);
    patchItem(id, "status = 'paused'");
  } else if (item.status == "running") {
    stopProgram(id, Running::Pause, "paused");
  }
}

void resumeDownload(i64 id) {
  const Item item = itemOr404(id);
  if (item.status == "paused" || item.status == "error" || item.status == "skipped") requeue(id);
}

void redoDownload(i64 id) {
  const Item item = itemOr404(id);
  // The file list stays: gallery-dl skips what is already on disk, and removing the item with its files has
  // to find them.
  if (item.status != "running" && item.status != "queued") requeue(id);
}

void skipDownload(i64 id) {
  const Item item = itemOr404(id);
  if (item.status == "running") return stopProgram(id, Running::Skip, "skipped");
  if (item.status == "queued") std::erase(queue().waiting, id);
  patchItem(id, "status = 'skipped'");
  maybeCompleteBatch(item.batchId);
}

Json removeDownload(i64 id, bool deleteFiles) {
  const Item item = itemOr404(id);
  auto& programs = queue().programs;
  if (const auto it = programs.find(id); it != programs.end()) {
    it->second->stopped = Running::Skip;
    it->second->child->kill();
    programs.erase(it);
  }
  std::erase(queue().waiting, id);

  Json result = {{"deleted", 0}, {"failed", Json::array()}};
  if (deleteFiles) result = deleteFilesOf(id, item.batchId);

  db().transaction([&] {
    db().run("DELETE FROM download_files WHERE item_id = ?", id);
    db().run("DELETE FROM download_logs WHERE item_id = ?", id);
    db().run("DELETE FROM download_items WHERE id = ?", id);
  });
  downloadRemovedEvents().emit({{"id", id}, {"batchId", item.batchId}});
  // The last unfinished item of a batch leaving completes it, so what it did download gets scanned.
  if (item.status == "queued" || item.status == "paused" || item.status == "running") maybeCompleteBatch(item.batchId);
  return result;
}

std::optional<i64> libraryForPath(const std::string& path) {
  const std::string resolved = resolvePath(path);
  for (Cursor c = db().query("SELECT path, library_id FROM folders"); c.next();)
    if (isUnder(resolved, resolvePath(c.sv(0)))) return c.i(1);
  return std::nullopt;
}

void resumeDownloads() {
  for (const i64 id : db().ids("SELECT id FROM download_items WHERE status = 'queued'")) queue().waiting.push_back(id);
  pump();
}

}  // namespace sakuya
