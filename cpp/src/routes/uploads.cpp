#include <charconv>
#include <cmath>
#include <map>

#include "app/config.hpp"
#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/events.hpp"
#include "core/validate.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

bool libraryExists(i64 id) { return db().getInt("SELECT 1 FROM libraries WHERE id = ?", id).has_value(); }

/** <time>-<random>, so that two files of one name never meet. */
std::string uniquePrefix() {
  char time[16];
  const auto end = std::to_chars(time, time + sizeof time, nowMs(), 36).ptr;
  return std::string(time, end) + "-" + toHex(randomBytes(3));
}

std::string uploadPath(const std::string& name) { return joinPath(app().uploadsDir, uniquePrefix() + "-" + sanitizeFilename(name)); }

/** The new media id, or nothing when nothing was indexed; the copy on disk is then removed. */
std::optional<i64> indexUpload(const std::string& dest, const std::string& name, i64 libraryId) {
  try {
    if (const auto id = indexFile(dest, libraryId, "upload")) return id;
  } catch (const std::exception& err) {
    logError("upload index failed for " + name + ": " + err.what());
  }
  removeAll(dest);
  return std::nullopt;
}

void tagUploads(i64 libraryId, const std::vector<i64>& mediaIds) {
  if (!mediaIds.empty() && aiTaggingEnabled() && modelReady())
    enqueueTagJob(mediaIds, "AI tag: " + std::to_string(mediaIds.size()) + " uploads", libraryId);
}

/** Longer than the gap between two files of one batch. */
constexpr i64 BATCH_OVER_MS = 3000;

/** Raw uploads arrive one file per request. They are tagged as one job, once no more are coming. */
struct Batch {
  std::map<i64, std::vector<i64>> untagged;
  int receiving = 0;
  TimerId over = 0;
} batch;

void tagWhenQuiet() {
  if (batch.receiving > 0) return;
  clearTimer(batch.over);
  batch.over = setTimer(BATCH_OVER_MS, [] {
    // One that has just started puts the timer on again when it ends.
    if (batch.receiving > 0) return;
    for (const auto& [libraryId, mediaIds] : std::exchange(batch.untagged, {})) tagUploads(libraryId, mediaIds);
  });
}

void upload(Request& req, Response& res) {
  Form form = req.form();
  const auto libraryId = parseNumber(form.field("libraryId").value_or(""));
  if (!libraryId || *libraryId != std::floor(*libraryId) || *libraryId <= 0) return res.error(400, "libraryId is required");
  if (!libraryExists(i64(*libraryId))) return res.error(404, "Library not found");
  std::vector<UploadedFile*> files;
  for (auto& file : form.files)
    if (file.field == "files") files.push_back(&file);
  if (files.empty()) return res.error(400, "No files provided");

  std::vector<i64> mediaIds;
  std::vector<std::string> rejected;
  for (auto* file : files) {
    if (mediaTypeForExt(extname(file->filename)).empty()) {
      rejected.push_back(file->filename);
      continue;
    }
    const std::string dest = uploadPath(file->filename);
    file->moveTo(dest);
    if (const auto id = indexUpload(dest, file->filename, i64(*libraryId))) mediaIds.push_back(*id);
    else rejected.push_back(file->filename);
  }
  tagUploads(i64(*libraryId), mediaIds);
  res.status(201).json({{"mediaIds", mediaIds}, {"rejected", rejected}});
}

/** One file, sent as the request body. A big video costs no more than the disk it lands on. */
void uploadRaw(Request& req, Response& res) {
  const Input in(req.queryObject(), true);
  const i64 libraryId = in.integer("libraryId", {.min = 1});
  const std::string name = in.text("name", 1);
  const auto answer = [&](const std::vector<i64>& mediaIds, const std::vector<std::string>& rejected) {
    res.status(201).json({{"mediaIds", mediaIds}, {"rejected", rejected}});
  };
  if (!libraryExists(libraryId)) return res.error(404, "Library not found");
  if (mediaTypeForExt(extname(name)).empty()) return answer({}, {name});

  batch.receiving++;
  const Finally received([] {
    batch.receiving--;
    tagWhenQuiet();
  });
  // Among the temporary files until it is whole, so that a killed server leaves no half upload for good.
  const std::string partial = joinPath(app().tempDir, "upload-" + uniquePrefix()), dest = uploadPath(name);
  req.saveBody(partial);
  renameFile(partial, dest);
  const auto id = indexUpload(dest, name, libraryId);
  if (!id) return answer({}, {name});
  batch.untagged[libraryId].push_back(*id);
  answer({*id}, {});
}

}  // namespace

void registerUploadRoutes(Router& router) {
  router.post("/api/uploads", upload);
  router.post("/api/uploads/raw", uploadRaw);
}

}  // namespace sakuya
