#include "routes/routes.hpp"
#include "services/media_files.hpp"

namespace sakuya {

void registerTrashRoutes(Router& router) {
  router.get("/api/trash", [](Request&, Response& res) { res.json(listTrash()); });

  router.get("/api/trash/:id/thumb", [](Request& req, Response& res) {
    const auto file = trashThumbPath(req.id());
    if (!file) return res.error(404, "No preview");
    res.file(*file, "max-age=0");
  });

  router.post("/api/trash/:id/restore", [](Request& req, Response& res) { res.json(restoreFromTrash(req.id())); });

  router.del("/api/trash/:id", [](Request& req, Response& res) { res.json(deleteFromTrash(req.id())); });

  router.del("/api/trash", [](Request&, Response& res) { res.json(emptyTrash()); });
}

}  // namespace sakuya
