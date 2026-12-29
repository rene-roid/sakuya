#include <algorithm>

#include "app/config.hpp"
#include "app/database.hpp"
#include "app/enums.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/validate.hpp"
#include "lib/idSets.hpp"
#include "lib/media.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

const char* const FOLDER = "id, library_id AS libraryId, path, status, created_at AS createdAt";

/** Libraries as the API shows them. In the user's order; before they first change it, the order of creation. */
Json librariesWhere(const std::string& where = "", const Values& params = {}) {
  Json out = db().rows(
      "SELECT id, name, type, thumbnail_media_id AS thumbnailMediaId, custom_image_path AS customImagePath, created_at AS createdAt,"
      " last_visited_at AS lastVisitedAt, sort_order AS sortOrder FROM libraries " + where + " ORDER BY sort_order, id",
      params);
  for (auto& row : out) {
    const i64 id = row["id"].get<i64>();
    row["itemCount"] = cachedUntil<i64>("library " + std::to_string(id), CHANGED_IDS | CHANGED_ATTRS,
                                        [&] { return db().count("SELECT COUNT(*) FROM media WHERE library_id = ?", id); });
    // The cover: an uploaded picture, else the item chosen for it, else the newest.
    Json thumb = nullptr;
    if (row["customImagePath"].is_null()) {
      thumb = row["thumbnailMediaId"];
      if (thumb.is_null()) thumb = orNull(db().getInt("SELECT id FROM media WHERE library_id = ? ORDER BY created_at DESC, id DESC LIMIT 1", id));
    }
    row["thumbMediaId"] = std::move(thumb);
    row["folders"] = db().rows(std::string("SELECT ") + FOLDER + " FROM folders WHERE library_id = ?", id);
  }
  return out;
}
Json libraryOr404(i64 id, const char* message = "Not found") {
  Json rows = librariesWhere("WHERE id = ?", {id});
  if (rows.empty()) throw HttpError(404, message);
  return std::move(rows[0]);
}

void updateLibrary(Request& req, Response& res) {
  const i64 id = req.id();
  const Input in(req.body());
  std::vector<std::string> sets;
  Values params;
  auto set = [&](const char* column, Value value) {
    sets.push_back(std::string(column) + " = ?");
    params.push_back(std::move(value));
  };
  if (const auto name = in.maybeText("name", 1, 120)) set("name", *name);
  if (const auto type = in.maybeOneOf("type", SAKUYA_LIBRARY_TYPES)) set("type", *type);
  if (in.isNull("thumbnailMediaId")) set("thumbnail_media_id", nullptr);
  else if (const auto thumb = in.maybeInteger("thumbnailMediaId")) set("thumbnail_media_id", *thumb);
  if (sets.empty()) return res.error(400, "Nothing to update");
  db().run("UPDATE libraries SET " + join(sets, ", ") + " WHERE id = ?", params, id);
  res.json(libraryOr404(id));
}

void deleteLibrary(Request& req, Response& res) {
  const i64 id = req.id();
  // The folders go first, so a scan running meanwhile can't add rows back, and the library last: when the
  // server stops halfway, it is still there to delete again.
  db().run("DELETE FROM folders WHERE library_id = ?", id);
  for (;;) {
    std::vector<i64> ids;
    std::vector<std::string> uploads;
    for (Cursor c = db().query("SELECT id, path, source FROM media WHERE library_id = ?", id); c.next();) {
      ids.push_back(c.i(0));
      if (c.sv(2) == "upload") uploads.push_back(c.s(1));
    }
    // Looked at again after each pass: an upload can land while the rows go in steps.
    if (ids.empty()) break;
    removeMediaRows(ids);
    Unlocked files;
    for (const auto& path : uploads) removeAll(path);
  }
  db().transaction([&] {
    db().run("DELETE FROM job_schedules WHERE library_id = ?", id);
    db().run("DELETE FROM libraries WHERE id = ?", id);
  });
  res.json({{"ok", true}});
}

void addFolder(Request& req, Response& res) {
  const i64 id = req.id();
  libraryOr404(id, "Library not found");
  const std::string path = resolvePath(Input(req.body()).text("path", 1));
  if (!isDirectory(path)) return res.error(400, "Not a directory: " + path);
  if (const auto shared = sharedFolder(id, path)) return res.error(409, *shared);
  auto attached = attachFolder(id, path);
  if (!attached.created) return res.error(409, "Folder already attached");
  res.status(201).json(attached.folder);
}

void removeFolder(Request& req, Response& res) {
  const i64 id = req.id();
  const Json folder = db().rowOrNull("SELECT library_id, path FROM folders WHERE id = ?", id);
  if (folder.is_null()) return res.error(404, "Not found");
  const i64 libraryId = folder["library_id"].get<i64>();
  const std::string root = folder["path"].get<std::string>();
  // What another folder of the library still covers stays: one inside this one, or one around it.
  const auto others = db().strings("SELECT path FROM folders WHERE library_id = ? AND id != ?", libraryId, id);
  for (;;) {
    std::vector<i64> mine;
    for (Cursor c = db().query("SELECT id, path FROM media WHERE library_id = ? AND source = 'folder'", libraryId); c.next();) {
      const auto path = c.sv(1);
      if (isUnder(path, root) && std::none_of(others.begin(), others.end(), [&](const auto& other) { return isUnder(path, other); }))
        mine.push_back(c.i(0));
    }
    // Looked at again after each pass, as a scan running meanwhile can add rows back until the folder is
    // gone. The folder goes last: when the server stops halfway, it is still there to remove again.
    if (mine.empty()) break;
    removeMediaRows(mine);
  }
  db().run("DELETE FROM folders WHERE id = ?", id);
  res.json({{"ok", true}});
}

void setCover(i64 id, const std::optional<std::string>& path) {
  const auto before = db().getText("SELECT custom_image_path FROM libraries WHERE id = ?", id);
  db().run("UPDATE libraries SET custom_image_path = ? WHERE id = ?", path, id);
  if (before) removeAll(*before);
}

void uploadCover(Request& req, Response& res) {
  const i64 id = req.id();
  libraryOr404(id);
  Form form = req.form();
  UploadedFile* file = form.file("file");
  if (!file) return res.error(400, "No file provided");
  // Only what the library itself takes for a picture: the file is served with a type from its extension,
  // and an .html or .svg would run script on the app's own address.
  std::string ext = lowerExt(file->filename);
  if (ext.empty()) ext = ".jpg";
  if (!IMAGE_EXTS.count(ext)) return res.error(400, "The cover must be an image");
  libraryOr404(id);
  const std::string path = joinPath(app().uploadsDir, "cover-" + std::to_string(id) + "-" + toHex(randomBytes(4)) + ext);
  file->moveTo(path);
  setCover(id, path);
  res.json(libraryOr404(id));
}

void dashboard(Request&, Response& res) {
  res.json({
      {"libraries", librariesWhere()},
      {"continueWatching", written(mediaList("WHERE m.view_progress > 0.01 AND m.view_progress < 0.98 ORDER BY m.last_viewed_at DESC LIMIT 12"))},
      {"recentlyViewed", written(mediaList("WHERE m.last_viewed_at IS NOT NULL ORDER BY m.last_viewed_at DESC LIMIT 12"))},
      {"recentlyAdded", written(mediaList("ORDER BY m.created_at DESC, m.id DESC LIMIT 12"))},
      {"likedCount", db().count("SELECT COUNT(*) FROM media WHERE liked = 1")},
      {"likedSampleId", orNull(db().getInt("SELECT id FROM media WHERE liked = 1 ORDER BY liked_at DESC, id DESC LIMIT 1"))},
  });
}

}  // namespace

Json libraryJson(i64 id) {
  Json rows = librariesWhere("WHERE id = ?", {id});
  return rows.empty() ? Json(nullptr) : std::move(rows[0]);
}

AttachedFolder attachFolder(i64 libraryId, const std::string& path) {
  const std::string find = std::string("SELECT ") + FOLDER + " FROM folders WHERE library_id = ? AND path = ?";
  Json existing = db().rowOrNull(find, libraryId, path);
  if (!existing.is_null()) return {std::move(existing), false};
  db().run("INSERT INTO folders (library_id, path, status, created_at) VALUES (?, ?, 'pending', ?)", libraryId, path, nowMs());
  return {db().rowOrNull(find, libraryId, path), true};
}

/*
 * A file belongs to one library, so a folder two of them share would stay empty in one, and deleting the
 * other would take its likes and tags along.
 */
std::optional<std::string> sharedFolder(i64 libraryId, const std::string& path) {
  for (Cursor c = db().query("SELECT l.name, f.path FROM folders f JOIN libraries l ON l.id = f.library_id WHERE f.library_id != ?", libraryId); c.next();)
    if (isUnder(path, c.sv(1)) || isUnder(c.sv(1), path)) return "The library \"" + c.s(0) + "\" already covers " + c.s(1);
  return std::nullopt;
}

void registerLibraryRoutes(Router& router) {
  router.get("/api/libraries", [](Request&, Response& res) { res.json(librariesWhere()); });
  router.get("/api/libraries/:id", [](Request& req, Response& res) {
    const Json library = libraryOr404(req.id());
    db().run("UPDATE libraries SET last_visited_at = ? WHERE id = ?", nowMs(), req.id());
    res.json(library);
  });
  router.post("/api/libraries", [](Request& req, Response& res) {
    const Input in(req.body());
    const std::string name = in.text("name", 1, 120), type = in.maybeOneOf("type", SAKUYA_LIBRARY_TYPES).value_or("mixed");
    // A new one goes to the bottom of the list.
    db().run("INSERT INTO libraries (name, type, created_at, sort_order) SELECT ?, ?, ?, COALESCE(MAX(sort_order), 0) + 1 FROM libraries", name,
             type, nowMs());
    res.status(201).json(libraryOr404(db().lastId()));
  });
  // Every id, in the order wanted.
  router.put("/api/libraries/order", [](Request& req, Response& res) {
    const auto ids = Input(req.body()).ids("ids", 1);
    db().transaction([&] {
      for (std::size_t i = 0; i < ids.size(); i++) db().run("UPDATE libraries SET sort_order = ? WHERE id = ?", i + 1, ids[i]);
    });
    res.json(librariesWhere());
  });
  router.patch("/api/libraries/:id", updateLibrary);
  router.del("/api/libraries/:id", deleteLibrary);
  router.post("/api/libraries/:id/folders", addFolder);
  router.del("/api/folders/:id", removeFolder);
  router.post("/api/libraries/:id/scan", [](Request& req, Response& res) { res.json({{"job", enqueueScanJob(req.id())}}); });

  router.get("/api/libraries/:id/cover", [](Request& req, Response& res) {
    const auto path = db().getText("SELECT custom_image_path FROM libraries WHERE id = ?", req.id());
    if (!path || !exists(*path)) return res.error(404, "No custom cover");
    // A cover from before only pictures were accepted can't run script when it is opened on its own.
    res.header("X-Content-Type-Options", "nosniff").header("Content-Security-Policy", "sandbox");
    res.file(*path, "max-age=3600");
  });
  router.post("/api/libraries/:id/cover", uploadCover);
  router.del("/api/libraries/:id/cover", [](Request& req, Response& res) {
    libraryOr404(req.id());
    setCover(req.id(), std::nullopt);
    res.json(libraryOr404(req.id()));
  });

  router.get("/api/dashboard", dashboard);
}

}  // namespace sakuya
