#include "helpers.hpp"
#include "routes/routes.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerLibraryRoutes, registerSystemRoutes, registerBoardRoutes, registerUploadRoutes});
  return a;
}
Json create(const Json& body) { return api().send("POST", "/api/libraries", body).json(); }
std::string at(const Json& library, const std::string& rest = "") { return "/api/libraries/" + library["id"].dump() + rest; }
std::string folder(const std::string& name) {
  const std::string path = joinPath(dataDir(), "folders", name);
  makeDirs(path);
  return path;
}
}  // namespace

TEST("libraries are renamed and reordered, and new ones go to the bottom") {
  auto names = [] { return pluck(api().get("/api/libraries").json(), "name"); };
  const Json a = create({{"name", "A"}}), b = create({{"name", "B"}}), c = create({{"name", "C"}});
  CHECK_EQ(names(), Json({"A", "B", "C"}));
  api().send("PUT", "/api/libraries/order", {{"ids", {c["id"], a["id"], b["id"]}}});
  api().send("PATCH", at(a), {{"name", "Renamed"}});
  create({{"name", "D"}});
  CHECK_EQ(names(), Json({"C", "Renamed", "B", "D"}));
}

TEST("a library is mixed unless it says otherwise, and a rename leaves its type alone") {
  CHECK_EQ(create({{"name", "plain"}})["type"], "mixed");
  const Json videos = create({{"name", "vids"}, {"type", "video"}});
  const Json renamed = api().send("PATCH", at(videos), {{"name", "clips"}}).json();
  CHECK_EQ(Json({renamed["name"], renamed["type"]}), Json({"clips", "video"}));
  CHECK_EQ(api().send("PATCH", at(videos), Json::object()).status, 400);
  CHECK_EQ(api().send("PATCH", at(videos), {{"thumbnailMediaId", 1.5}}).status, 400);
  CHECK_EQ(api().send("PATCH", "/api/libraries/999999", {{"name", "x"}}).status, 404);
}

TEST("a folder belongs to one library") {
  const Json a = create({{"name", "holder"}}), b = create({{"name", "newcomer"}});
  const std::string outer = folder("shared"), inner = folder("shared/inner");
  CHECK_EQ(api().send("POST", at(a, "/folders"), {{"path", inner}}).status, 201);
  CHECK_EQ(api().send("POST", at(a, "/folders"), {{"path", inner}}).status, 409);
  for (const auto& taken : {inner, outer}) {
    const auto res = api().send("POST", at(b, "/folders"), {{"path", taken}});
    CHECK_EQ(res.status, 409);
    CHECK(contains(res.json()["error"].get<std::string>(), "\"holder\""));
  }
  CHECK_EQ(api().send("POST", at(a, "/folders"), {{"path", outer}}).status, 201);
  CHECK_EQ(api().send("POST", at(a, "/folders"), {{"path", joinPath(outer, "not-there")}}).status, 400);
}

TEST("a cover has to be a picture, and is served so that it can't run script") {
  const Json lib = create({{"name", "cover"}});
  auto upload = [&](const std::string& name, const std::string& data) {
    const auto [body, type] = formWith("file", name, data);
    return api().sendRaw("POST", at(lib, "/cover"), type, body).status;
  };
  for (const char* name : {"cover.html", "cover.svg"}) CHECK_EQ(upload(name, "<script>alert(1)</script>"), 400);
  CHECK_EQ(api().get(at(lib, "/cover")).status, 404);
  const std::string png = pngOf(4, 4, "#000000");
  CHECK_EQ(upload("cover.png", png), 200);
  CHECK_EQ(upload("again.png", png), 200);
  const auto served = api().get(at(lib, "/cover"));
  CHECK_EQ(served.header("content-type"), "image/png");
  CHECK_EQ(served.header("content-security-policy"), "sandbox");
  CHECK(served.body == png);
  CHECK_EQ(listDir(app().uploadsDir).size(), 1);  // the one before is gone
  CHECK_EQ(api().send("DELETE", at(lib, "/cover")).json()["customImagePath"], nullptr);
  CHECK_EQ(listDir(app().uploadsDir).size(), 0);
}

TEST("the dashboard counts and lists") {
  const i64 lib = addLibrary("dash");
  const i64 seen = addMedia(lib, "/d/seen.mp4", {"video", 1, 10}), fresh = addMedia(lib, "/d/new.png", {"image", 1, nowMs() + 1000, true});
  sqlRun("UPDATE media SET view_progress = 0.5, last_viewed_at = 5 WHERE id = ?", seen);
  const Json d = api().get("/api/dashboard").json();
  CHECK_EQ(pluck(d["continueWatching"], "id"), Json({seen}));
  CHECK_EQ(pluck(d["recentlyViewed"], "id"), Json({seen}));
  CHECK_EQ(d["recentlyAdded"][0]["id"], fresh);
  CHECK_EQ(Json({d["likedCount"], d["likedSampleId"]}), Json({1, fresh}));
}

TEST("a settings request with anything wrong in it saves nothing") {
  const Json before = api().get("/api/settings").json();
  for (const auto& [key, value] : std::vector<std::pair<const char*, const char*>>{
           {"accent_color", "red"}, {"downloader_concurrency", "99"}, {"backup_keep", "0"}, {"gif_as_video", "yes"}, {"not_a_setting", "1"}}) {
    const auto res = api().send("PATCH", "/api/settings", {{"dashboard_hero", "0"}, {key, value}});
    CHECK_EQ(res.status, 400);
    CHECK(contains(res.json()["error"].get<std::string>(), key));
  }
  CHECK_EQ(api().get("/api/settings").json(), before);
  CHECK_EQ(api().send("PATCH", "/api/settings", {{"accent_color", "#12abEF"}}).json()["accent_color"], "#12abEF");
}

TEST("system info: sizes and version") {
  writeFile(joinPath(app().thumbsDir, "probe.webp"), std::string(1234, 'x'));
  const Json info = api().get("/api/system").json();
  CHECK_EQ(info["thumbBytes"], 1234);
  CHECK_EQ(info["version"], SAKUYA_VERSION);
  CHECK(info["dbBytes"] > 0);
  CHECK_EQ(api().get("/api/system/storage").json()["locked"], "config");
  CHECK_EQ(api().send("POST", "/api/system/storage/migrate", {{"target", "home"}}).status, 400);
}

TEST("schedules: global and per library, changed field by field") {
  const i64 lib = addLibrary("scheduled");
  auto set = [](const Json& body) { return api().send("PATCH", "/api/job-schedules", body).status; };
  CHECK_EQ(set({{"jobType", "scan"}, {"mode", "interval"}, {"intervalMinutes", 60}}), 200);
  CHECK_EQ(set({{"jobType", "scan"}, {"intervalMinutes", 30}}), 200);
  CHECK_EQ(set({{"jobType", "tag"}, {"libraryId", lib}, {"useGlobal", true}}), 200);
  CHECK_EQ(set({{"jobType", "dance"}}), 400);
  const Json all = api().get("/api/job-schedules").json();
  CHECK_EQ(all["globals"]["scan"], Json({{"mode", "interval"}, {"intervalMinutes", 30}}));
  CHECK_EQ(all["perLibrary"][std::to_string(lib)]["tag"], Json({{"mode", "off"}, {"intervalMinutes", 0}, {"useGlobal", true}}));
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM job_schedules WHERE job_type = 'scan'"), 1);
}

TEST("another website cannot write, the app and other clients can") {
  using Headers = Api::Headers;
  auto post = [](const char* path, const char* type, const Headers& headers) { return api().sendRaw("POST", path, type, *type ? "{\"name\":\"x\"}" : "", headers).status; };
  const char* json = "application/json";
  CHECK_EQ(post("/api/boards", json, {{"Sec-Fetch-Site", "cross-site"}}), 403);
  for (const char* site : {"same-origin", "none"}) CHECK_EQ(post("/api/boards", json, {{"Sec-Fetch-Site", site}}), 201);
  CHECK_EQ(post("/api/boards", json, {}), 201);
  CHECK_EQ(api().get("/api/health", {{"Sec-Fetch-Site", "cross-site"}}).status, 200);
  // Another app on this machine, on a port of its own, can send a form but not JSON.
  const char* clear = "/api/system/clear-thumbnails";
  CHECK_EQ(post(clear, "text/plain", {{"Sec-Fetch-Site", "same-site"}}), 403);
  CHECK_EQ(post(clear, "", {{"Sec-Fetch-Site", "same-site"}, {"X-Sakuya", "1"}}), 200);
  // Over plain http on a network address browsers send an Origin and no Sec-Fetch-Site.
  CHECK_EQ(post(clear, "text/plain", {{"Origin", "http://elsewhere.example"}}), 403);
  CHECK_EQ(post(clear, "", {{"Origin", "http://192.168.1.5:3777"}, {"X-Sakuya", "1"}}), 200);
}

TEST("what isn't there is a 404, and a wrong shape a 400") {
  CHECK_EQ(api().send("POST", "/api/libraries/abc/scan", Json::object()).status, 400);
  CHECK_EQ(api().get("/api/libraries/999999").status, 404);
  CHECK_EQ(api().get("/api/nothing-here").status, 404);
  CHECK_EQ(api().sendRaw("POST", "/api/libraries", "application/json", "{broken").status, 400);
  CHECK_EQ(api().send("POST", "/api/libraries", {{"name", ""}}).status, 400);
}
