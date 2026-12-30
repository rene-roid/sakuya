#include "app/settings.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"

namespace sakuya {

void registerBackupRoutes(Router& router) {
  router.get("/api/backups", [](Request&, Response& res) {
    res.json({{"backups", listBackups()}, {"keep", backupKeep()}, {"dir", backupsDir()}});
  });

  /** Queue a backup now. Answers with the job, which a caller polls through /api/jobs until it is done. */
  router.post("/api/backups", [](Request&, Response& res) { res.status(202).json(enqueueBackupJob()); });
}

}  // namespace sakuya
