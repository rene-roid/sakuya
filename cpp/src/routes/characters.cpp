#include "core/validate.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

struct Page {
  i64 offset, limit;
};
Page pageOf(const Request& req) {
  const Input in(req.queryObject(), true);
  return {in.maybeInteger("offset", {.min = 0}).value_or(0), in.maybeInteger("limit", {1, 200}).value_or(60)};
}
std::string nameIn(Request& req) { return Input(req.body()).text("name", 1, 200); }
i64 idIn(Request& req, const char* key) { return Input(req.body()).integer(key, {.min = 1}); }

}  // namespace

void registerCharacterRoutes(Router& router) {
  router.get("/api/characters/status", [](Request&, Response& res) { res.json(characterStatus()); });

  router.post("/api/characters/download", [](Request&, Response& res) {
    const Json status = characterStatus().at("status");
    if (status == "downloading") return res.error(409, "Download already running");
    if (status == "ready") return res.error(409, "Character models already downloaded");
    res.json({{"job", enqueueCharacterModelDownload()}});
  });

  router.post("/api/characters/run", [](Request&, Response& res) {
    if (!characterModelsReady()) return res.error(409, "Character models not downloaded");
    const Json job = catchUpEveryLibrary("characters");
    if (job.is_null()) return res.error(409, "Every file has been scanned for characters");
    res.json({{"job", job}});
  });

  router.get("/api/characters", [](Request& req, Response& res) { res.json(listCharacters(req.query("hidden") == "1")); });
  router.get("/api/characters/crops/:detectionId",
             [](Request& req, Response& res) { res.file(detectionCropPath(req.id("detectionId")), "max-age=3600"); });
  router.get("/api/characters/:id", [](Request& req, Response& res) { res.json(getCharacter(req.id())); });
  router.get("/api/characters/:id/media", [](Request& req, Response& res) {
    const Page page = pageOf(req);
    res.json(characterMedia(req.id(), page.offset, page.limit));
  });
  router.get("/api/characters/:id/detections", [](Request& req, Response& res) {
    const Page page = pageOf(req);
    res.json(characterDetections(req.id(), page.offset, page.limit));
  });

  router.post("/api/characters/:id/name", [](Request& req, Response& res) {
    const std::string name = nameIn(req);
    res.json(nameCharacter(req.id(), name));
  });
  router.post("/api/characters/:id/dismiss-suggestion", [](Request& req, Response& res) { res.json(dismissSuggestion(req.id())); });
  router.post("/api/characters/:id/accept-suggestion", [](Request& req, Response& res) { res.json(acceptSuggestion(req.id())); });
  router.post("/api/characters/:id/merge", [](Request& req, Response& res) {
    const i64 into = idIn(req, "into");
    res.json(mergeCharacters(req.id(), into));
  });
  router.post("/api/characters/:id/hidden", [](Request& req, Response& res) {
    const bool hidden = Input(req.body()).boolean("hidden");
    res.json(setCharacterHidden(req.id(), hidden));
  });
  router.post("/api/characters/:id/cover", [](Request& req, Response& res) {
    const i64 detectionId = idIn(req, "detectionId");
    res.json(setCharacterCover(req.id(), detectionId));
  });

  router.post("/api/character-detections/:id/reject", [](Request& req, Response& res) { res.json(rejectDetection(req.id())); });
  router.post("/api/character-detections/:id/assign", [](Request& req, Response& res) {
    const i64 characterId = idIn(req, "characterId");
    res.json(assignDetection(req.id(), characterId));
  });
  router.post("/api/character-detections/:id/name", [](Request& req, Response& res) {
    const std::string name = nameIn(req);
    res.json(nameDetection(req.id(), name));
  });

  router.get("/api/media/:id/detections", [](Request& req, Response& res) { res.json(mediaDetections(req.id())); });
}

}  // namespace sakuya
