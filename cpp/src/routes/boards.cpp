#include "app/database.hpp"
#include "core/validate.hpp"
#include "lib/media.hpp"
#include "routes/routes.hpp"

namespace sakuya {
namespace {

Json boardsWhere(const std::string& tail, const Values& params = {}) {
  return db().rows(
      "SELECT b.id, b.name, b.created_at AS createdAt, (SELECT COUNT(*) FROM board_media WHERE board_id = b.id) AS itemCount,"
      " (SELECT media_id FROM board_media WHERE board_id = b.id ORDER BY added_at DESC LIMIT 1) AS thumbMediaId FROM boards b " + tail,
      params);
}
Json boardOr404(i64 id) {
  Json rows = boardsWhere("WHERE b.id = ?", {id});
  if (rows.empty()) throw HttpError(404, "Not found");
  return std::move(rows[0]);
}

std::string nameIn(const Input& in) { return in.text("name", 1, 120, true); }

/** Runs `sql`, which ends in "IN (", for the ids in the body, then answers with the board. */
void changeItems(Request& req, Response& res, const std::string& sql, const Values& params) {
  const i64 id = req.id();
  boardOr404(id);
  const auto ids = Input(req.body()).ids("mediaIds", 1);
  db().transaction([&] {
    for (const auto& part : chunked(ids, ID_CHUNK)) db().run(sql + placeholders(part.size()) + ")", id, params, part);
  });
  res.json(boardOr404(id));
}

const char* const SAVED_SEARCH = "id, name, query, created_at AS createdAt";

}  // namespace

void registerBoardRoutes(Router& router) {
  router.get("/api/boards", [](Request&, Response& res) { res.json(boardsWhere("ORDER BY b.created_at")); });
  router.get("/api/boards/:id", [](Request& req, Response& res) { res.json(boardOr404(req.id())); });
  router.post("/api/boards", [](Request& req, Response& res) {
    db().run("INSERT INTO boards (name, created_at) VALUES (?, ?)", nameIn(Input(req.body())), nowMs());
    res.status(201).json(boardOr404(db().lastId()));
  });
  router.patch("/api/boards/:id", [](Request& req, Response& res) {
    const i64 id = req.id();
    db().run("UPDATE boards SET name = ? WHERE id = ?", nameIn(Input(req.body())), id);
    res.json(boardOr404(id));
  });
  // What is in it goes along (ON DELETE CASCADE); the media themselves stay.
  router.del("/api/boards/:id", [](Request& req, Response& res) {
    db().run("DELETE FROM boards WHERE id = ?", req.id());
    res.json({{"ok", true}});
  });
  // Taken from media, not inserted as given: an id deleted since the client loaded it would break the
  // reference and fail the whole add.
  router.post("/api/boards/:id/media", [](Request& req, Response& res) {
    changeItems(req, res, "INSERT OR IGNORE INTO board_media (board_id, media_id, added_at) SELECT ?, id, ? FROM media WHERE id IN (", {nowMs()});
  });
  // A POST, as not every client can send a DELETE with a body.
  router.post("/api/boards/:id/media/remove-batch", [](Request& req, Response& res) {
    changeItems(req, res, "DELETE FROM board_media WHERE board_id = ? AND media_id IN (", {});
  });
  router.del("/api/boards/:id/media/:mediaId", [](Request& req, Response& res) {
    db().run("DELETE FROM board_media WHERE board_id = ? AND media_id = ?", req.id(), req.id("mediaId"));
    res.json({{"ok", true}});
  });

  // The query string of the Explore page, to open again as /explore?<query>.
  router.get("/api/saved-searches", [](Request&, Response& res) {
    res.json(db().rows(std::string("SELECT ") + SAVED_SEARCH + " FROM saved_searches ORDER BY created_at"));
  });
  router.post("/api/saved-searches", [](Request& req, Response& res) {
    const Input in(req.body());
    const std::string name = nameIn(in), query = in.text("query", 0, 2000);
    // Saving under a name that exists replaces it, so the list doesn't fill with near duplicates.
    Json rows = db().rows(std::string("INSERT INTO saved_searches (name, query, created_at) VALUES (?, ?, ?)"
                                      " ON CONFLICT (name) DO UPDATE SET query = excluded.query RETURNING ") + SAVED_SEARCH,
                          name, query, nowMs());
    res.status(201).json(rows[0]);
  });
  router.del("/api/saved-searches/:id", [](Request& req, Response& res) {
    db().run("DELETE FROM saved_searches WHERE id = ?", req.id());
    res.json({{"ok", true}});
  });
}

}  // namespace sakuya
