#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {

void registerSemanticRoutes(Router& router) {
  router.get("/api/semantic/status", [](Request&, Response& res) { res.json(semanticStatus()); });

  router.post("/api/semantic/download", [](Request&, Response& res) {
    const Json status = semanticStatus().at("status");
    if (status == "downloading") return res.error(409, "Download already running");
    if (status == "ready") return res.error(409, "Search model already downloaded");
    res.json({{"job", enqueueClipModelDownload()}});
  });

  router.post("/api/semantic/run", [](Request&, Response& res) {
    if (!clipModelsReady()) return res.error(409, "Search model not downloaded");
    const Json job = catchUpEveryLibrary("embeddings");
    if (job.is_null()) return res.error(409, "Every file is already indexed");
    res.json({{"job", job}});
  });
}

}  // namespace sakuya
