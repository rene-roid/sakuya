#include "app/config.hpp"
#include "core/validate.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {

void registerTaggerRoutes(Router& router) {
  router.get("/api/tagger/status", [](Request&, Response& res) { res.json(taggerStatus()); });

  router.get("/api/tagger/models", [](Request&, Response& res) {
    Json out = Json::array();
    for (const auto& m : TAGGER_MODELS) out.push_back({{"id", m.id}, {"label", m.label}, {"repo", m.repo}});
    res.json(out);
  });

  router.post("/api/tagger/select", [](Request& req, Response& res) {
    selectModel(Input(req.body()).text("modelId", 1));
    res.json(taggerStatus());
  });

  router.post("/api/tagger/hash-all", [](Request&, Response& res) {
    const Json job = catchUpEveryLibrary("hash");
    if (job.is_null()) return res.error(409, "No images need hashing");
    res.json({{"job", job}});
  });

  router.post("/api/tagger/download", [](Request&, Response& res) {
    const Json status = taggerStatus().at("status");
    if (status == "downloading") return res.error(409, "Download already running");
    if (status == "ready") return res.error(409, "Model already downloaded");
    res.json({{"job", enqueueModelDownload()}});
  });

  router.post("/api/tagger/tag-all", [](Request&, Response& res) {
    if (!modelReady()) return res.error(409, "Tagger model not downloaded");
    const Json job = catchUpEveryLibrary("tag");
    if (job.is_null()) return res.error(409, "No untagged files");
    res.json({{"job", job}});
  });
}

}  // namespace sakuya
