#include <cmath>
#include <filesystem>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/validate.hpp"
#include "routes/routes.hpp"
#include "services/downloads.hpp"

namespace sakuya {
namespace {

Json cookieJson(i64 id) { return db().rowOrNull("SELECT id, filename, uploaded_at AS uploadedAt FROM download_cookies WHERE id = ?", id); }

void status(Request&, Response& res) {
  const GalleryDl found = detectGalleryDl();
  res.json({{"installed", found.path.has_value()}, {"path", orNull(found.path)}, {"version", orNull(found.version)}});
}

void addCookies(Request& req, Response& res) {
  Form form = req.form();
  Json created = Json::array();
  for (auto& file : form.files) {
    if (file.field != "files") continue;
    const std::string name = sanitizeFilename(file.filename.empty() ? "cookies.txt" : file.filename);
    const std::string path = joinPath(app().downloaderCookiesDir, toHex(randomBytes(6)) + "-" + name);
    {
      Unlocked moving;
      file.moveTo(path);
    }
    db().run("INSERT INTO download_cookies (filename, stored_path, uploaded_at) VALUES (?, ?, ?)", name, path, nowMs());
    created.push_back(cookieJson(db().lastId()));
  }
  if (created.empty()) return res.error(400, "No files provided");
  res.status(201).json(created);
}

void deleteCookie(Request& req, Response& res) {
  const i64 id = req.id();
  const auto path = db().getText("SELECT stored_path FROM download_cookies WHERE id = ?", id);
  if (!path) return res.error(404, "Not found");
  std::error_code ignored;
  std::filesystem::remove(P(*path), ignored);
  db().run("DELETE FROM download_cookies WHERE id = ?", id);
  res.json({{"ok", true}});
}

void addBatch(Request& req, Response& res) {
  const Input in(req.body());
  NewDownloads batch{.libraryId = in.integer("libraryId", {.min = 1}), .folderPath = resolvePath(in.text("folderPath", 1)), .urls = in.texts("urls", 1)};
  for (const auto& url : batch.urls)
    if (url.empty()) Input::fail("urls", "Must not be empty");
  batch.extraArgs = in.maybeText("extraArgs");
  if (!in.isNull("cookieFileId")) batch.cookieFileId = in.maybeInteger("cookieFileId", {.min = 1});

  if (!db().getInt("SELECT 1 FROM libraries WHERE id = ?", batch.libraryId)) return res.error(404, "Library not found");
  // Already in this library: nothing new is attached, so nothing new can be shared.
  if (libraryForPath(batch.folderPath) != batch.libraryId)
    if (const auto shared = sharedFolder(batch.libraryId, batch.folderPath)) return res.error(409, *shared);
  if (batch.cookieFileId && !db().getInt("SELECT 1 FROM download_cookies WHERE id = ?", *batch.cookieFileId)) return res.error(400, "Cookie file not found");

  makeDirs(batch.folderPath);
  attachFolder(batch.libraryId, batch.folderPath);
  res.status(201).json(enqueueDownloads(batch));
}

/** A route that does something to one item. */
template <void (*Do)(i64)>
void onItem(Request& req, Response& res) {
  Do(req.id());
  res.json({{"ok", true}});
}

void removeItem(Request& req, Response& res) {
  const bool files = Input(req.body()).maybeBoolean("deleteFiles").value_or(false);
  Json removed = removeDownload(req.id(), files);
  res.json({{"ok", true}, {"deleted", removed["deleted"]}, {"failed", removed["failed"]}});
}

void logs(Request& req, Response& res) {
  double after = 0;
  if (const auto text = req.query("after"); text && !text->empty()) {
    after = parseNumber(*text).value_or(-1);
    if (after < 0 || after != std::floor(after) || after > 9e15) throw HttpError(400, "Invalid id");
  }
  res.json(downloadLogs(req.id(), static_cast<i64>(after)));
}

void consoleStart(Request& req, Response& res) {
  const std::string command = trim(Input(req.body()).text("command", 1));
  try {
    startConsole(command);
  } catch (const HttpError&) {
    throw;
  } catch (const std::exception& err) {
    return res.error(400, err.what());
  }
  res.json(consoleStatus());
}

/** Sends every event of `from` for as long as the stream is open. */
template <class T>
void forward(EventStream& stream, Events<T>& from, const std::function<Json(const T&)>& message) {
  const int id = from.on([stream, message](const T& value) mutable { stream.send(message(value)); });
  stream.onClose([&from, id] { from.off(id); });
}

void consoleStream(Request&, Response& res) {
  EventStream stream = res.events();
  stream.send({{"type", "snapshot"}, {"buffer", consoleBuffer()}, {"status", consoleStatus()}});
  forward<std::string>(stream, consoleDataEvents(), [](const auto& chunk) { return Json{{"type", "data"}, {"chunk", chunk}}; });
  forward<Json>(stream, consoleStatusEvents(), [](const auto& now) { return Json{{"type", "status"}, {"status", now}}; });
}

void downloadStream(Request&, Response& res) {
  EventStream stream = res.events();
  stream.send({{"type", "snapshot"}, {"batches", listDownloads()}});
  forward<Json>(stream, downloadBatchEvents(), [](const auto& batch) { return Json{{"type", "batch"}, {"batch", batch}}; });
  forward<Json>(stream, downloadItemEvents(), [](const auto& item) { return Json{{"type", "item"}, {"item", item}}; });
  forward<Json>(stream, downloadLogEvents(), [](const auto& log) { return Json{{"type", "log"}, {"log", log}}; });
  forward<Json>(stream, downloadRemovedEvents(), [](const auto& gone) {
    return Json{{"type", "removed"}, {"id", gone["id"]}, {"batchId", gone["batchId"]}};
  });
}

}  // namespace

void registerDownloaderRoutes(Router& router) {
  router.get("/api/downloader/status", status);
  router.post("/api/downloader/install", [](Request&, Response& res) {
    if (detectGalleryDl().path) return res.error(409, "gallery-dl is already installed");
    res.json({{"job", installGalleryDl()}});
  });
  router.get("/api/downloader/resolve-path", [](Request& req, Response& res) {
    const std::string path = req.query("path").value_or("");
    const auto id = trim(path).empty() ? std::nullopt : libraryForPath(path);
    res.json({{"library", id ? libraryJson(*id) : Json(nullptr)}});
  });

  router.get("/api/downloader/cookies", [](Request&, Response& res) {
    res.json(db().rows("SELECT id, filename, uploaded_at AS uploadedAt FROM download_cookies ORDER BY id"));
  });
  router.post("/api/downloader/cookies", addCookies);
  router.del("/api/downloader/cookies/:id", deleteCookie);

  router.post("/api/downloader/batches", addBatch);
  router.get("/api/downloader/batches", [](Request&, Response& res) { res.json(listDownloads()); });
  router.get("/api/downloader/items/:id/logs", logs);
  router.post("/api/downloader/items/:id/pause", onItem<pauseDownload>);
  router.post("/api/downloader/items/:id/resume", onItem<resumeDownload>);
  router.post("/api/downloader/items/:id/skip", onItem<skipDownload>);
  router.post("/api/downloader/items/:id/redo", onItem<redoDownload>);
  router.del("/api/downloader/items/:id", removeItem);

  router.get("/api/downloader/console/status", [](Request&, Response& res) { res.json(consoleStatus()); });
  router.post("/api/downloader/console/start", consoleStart);
  router.post("/api/downloader/console/input", [](Request& req, Response& res) {
    writeConsole(Input(req.body()).text("text"));
    res.json({{"ok", true}});
  });
  router.post("/api/downloader/console/stop", [](Request&, Response& res) {
    stopConsole();
    res.json({{"ok", true}});
  });
  router.get("/api/downloader/console/stream", consoleStream);
  router.get("/api/downloader/stream", downloadStream);
}

}  // namespace sakuya
