#include <algorithm>
#include <atomic>
#include <filesystem>
#include <thread>

#include "app/config.hpp"
#include "app/settings.hpp"
#include "core/paths.hpp"
#include "helpers.hpp"
#include "routes/routes.hpp"
#include "services/downloads.hpp"
#include "services/media_files.hpp"

#ifndef _WIN32
#include <unistd.h>
#endif

using namespace sakuya;
using namespace sakuya::test;

// The stand-ins for gallery-dl are shell scripts, so on Windows only the tests without one run.
#ifndef _WIN32

namespace {
/** A shell script as the gallery-dl to use from now on. */
void useGalleryDl(const std::string& path, const std::string& script) {
  writeFile(path, "#!/bin/sh\n" + script);
  std::filesystem::permissions(P(path), std::filesystem::perms(0755));
  Locked lock;
  setSetting("gallery_dl_path", path);
}

/**
 * A stand-in whose `--version` takes 300 ms, like a cold start of the real program. Every version check and
 * every download it is asked for is added to a log of its own.
 */
struct FakeGalleryDl {
  std::string path;
  explicit FakeGalleryDl(const std::string& name) : path(joinPath(dataDir(), name)) {
    useGalleryDl(path, "if [ \"$1\" = \"--version\" ]; then echo x >> '" + path + ".versions'; sleep 0.3; echo 1.0.0; exit 0; fi\necho \"$1\" >> '" + path +
                           ".runs'\n");
  }
  std::vector<std::string> lines(const std::string& log) const {
    if (!exists(path + log)) return {};
    auto out = split(trim(readFile(path + log)), '\n');
    std::sort(out.begin(), out.end());
    return out;
  }
};

i64 library(const std::string& name, const std::string& folder = "") {
  const i64 id = addLibrary(name);
  if (!folder.empty()) {
    makeDirs(folder);
    sqlRun("INSERT INTO folders (library_id, path, created_at) VALUES (?, ?, 1)", id, folder);
  }
  return id;
}
/** The ids of the items made. */
std::vector<i64> enqueue(i64 library, const std::string& folder, const std::vector<std::string>& urls) {
  Locked lock;
  std::vector<i64> out;
  const Json batch = enqueueDownloads({.libraryId = library, .folderPath = folder, .urls = urls});
  for (const auto& item : batch["items"]) out.push_back(item["id"].get<i64>());
  return out;
}
std::string statusOf(i64 id) { return sqlOne("SELECT status FROM download_items WHERE id = ?", id).get<std::string>(); }
void waitFor(const std::vector<i64>& items, const std::string& status) {
  for (const i64 id : items) waitUntil([&] { return db().getText("SELECT status FROM download_items WHERE id = ?", id) == status; });
}
/** Every scan that was queued has run. */
void waitForScan() {
  const i64 id = sqlOne("SELECT MAX(id) FROM jobs WHERE type = 'scan'").get<i64>();
  CHECK_EQ(waitForJob(id)["status"], "done");
}
std::vector<std::string> namesIn(const std::string& folder) {
  std::vector<std::string> out;
  for (const auto& entry : listDir(folder)) out.push_back(entry.name);
  std::sort(out.begin(), out.end());
  return out;
}
const std::string& target() {
  static const std::string folder = [] {
    const std::string path = joinPath(dataDir(), "downloads");
    makeDirs(path);
    return path;
  }();
  return folder;
}
i64 anyLibrary() {
  static const i64 id = library("downloads");
  return id;
}
}  // namespace

TEST("an item paused while gallery-dl is being located stays paused and never runs") {
  const FakeGalleryDl fake("gallery-dl-pause");
  const auto items = enqueue(anyLibrary(), target(), {"https://example.com/a"});
  waitUntil([&] { return exists(fake.path + ".versions"); });
  {
    Locked lock;
    pauseDownload(items[0]);
  }
  sleepMs(700);
  CHECK_EQ(statusOf(items[0]), "paused");
  CHECK_EQ(fake.lines(".runs"), Json::array());
}

TEST("gallery-dl is located once, not once per downloaded item") {
  const FakeGalleryDl fake("gallery-dl-cached");
  const std::vector<std::string> urls = {"https://example.com/1", "https://example.com/2", "https://example.com/3"};
  waitFor(enqueue(anyLibrary(), target(), urls), "done");
  CHECK_EQ(fake.lines(".runs"), urls);
  CHECK_EQ(fake.lines(".versions").size(), 1);
}

TEST("two console sessions started at once leave one running and refuse the other") {
  const FakeGalleryDl fake("gallery-dl-console");
  std::atomic<int> started = 0, refused = 0;
  const auto start = [&] {
    Locked lock;
    try {
      startConsole("--help");
      started++;
    } catch (const HttpError& err) {
      refused += err.status == 409;
    }
  };
  std::thread one(start), two(start);
  one.join();
  two.join();
  CHECK_EQ(started.load(), 1);
  CHECK_EQ(refused.load(), 1);
  {
    Locked lock;
    stopConsole();
  }
  waitUntil([] { return !consoleStatus()["running"].get<bool>(); });
}

TEST("a console session shows what the program prints, and passes on what is typed") {
  static Api api({registerDownloaderRoutes});
  useGalleryDl(joinPath(dataDir(), "gallery-dl-ask"),
               "if [ \"$1\" = \"--version\" ]; then echo 1.0.0; exit 0; fi\nfor arg in \"$@\"; do echo \"<$arg>\"; done\nprintf 'code? '\nread code\necho \"got $code\"\n");
  CHECK_EQ(api.send("POST", "/api/downloader/console/input", {{"text", "x"}}).status, 409);
  const Json status = api.send("POST", "/api/downloader/console/start", {{"command", " oauth:pixiv --range=\"1 - 5\" it\"'\"s "}}).json();
  CHECK_EQ(status["running"], true);
  CHECK_EQ(status["command"], "oauth:pixiv --range=\"1 - 5\" it\"'\"s");
  CHECK_EQ(api.send("POST", "/api/downloader/console/start", {{"command", "x"}}).status, 409);
  waitUntil([] { return contains(consoleBuffer(), "code? "); });
  CHECK_EQ(api.send("POST", "/api/downloader/console/input", {{"text", "1234"}}).status, 200);
  waitUntil([] { return !consoleStatus()["running"].get<bool>(); });
  Locked lock;
  CHECK(startsWith(consoleBuffer(), "$ gallery-dl oauth:pixiv"));
  for (const auto* text : {"<oauth:pixiv>", "<--range=1 - 5>", "<it's>", "got 1234", "[process exited with code 0]"}) CHECK(contains(consoleBuffer(), text));
}

TEST("downloads write a metadata sidecar, and the scan after the batch reads its artist and post URL") {
  const std::string folder = joinPath(dataDir(), "with-metadata"), source = joinPath(dataDir(), "post.png");
  const i64 lib = library("metadata", folder);
  writeFile(source, pngOf(8, 8, "#336699"));
  // Like the real program: --write-metadata puts <file>.json next to each file, and only the media path is printed.
  useGalleryDl(joinPath(dataDir(), "gallery-dl-metadata"), "if [ \"$1\" = \"--version\" ]; then echo 1.0.0; exit 0; fi\nout='" + folder +
                                                               "/danbooru_4242.png'\ncp '" + source + R"(' "$out"
for arg in "$@"; do
  if [ "$arg" = "--write-metadata" ]; then
    printf '%s' '{"category":"danbooru","id":4242,"tag_string_artist":"david_revoy","tag_string_copyright":"pepper&carrot"}' > "$out.json"
  fi
done
echo "$out"
)");
  const auto items = enqueue(lib, folder, {"https://example.com/post/4242"});
  waitFor(items, "done");
  waitForScan();
  CHECK_EQ(namesIn(folder), Json({"danbooru_4242.png", "danbooru_4242.png.json"}));
  CHECK_EQ(sqlAll("SELECT filename, source_url AS url FROM media WHERE library_id = ?", lib),
           Json::array({{{"filename", "danbooru_4242.png"}, {"url", "https://danbooru.donmai.us/posts/4242"}}}));
  CHECK_EQ(sqlAll("SELECT t.name, t.category, mt.source FROM media_tags mt JOIN tags t ON t.id = mt.tag_id JOIN media m ON m.id = mt.media_id"
                  " WHERE m.library_id = ? ORDER BY t.name", lib),
           Json::parse(R"([{"name":"david_revoy","category":"artist","source":"meta"},{"name":"pepper&carrot","category":"copyright","source":"meta"}])"));
}

TEST("removing a download with its files trashes each sidecar with its file, and reports a file it could not move") {
  const std::string folder = joinPath(dataDir(), "remove-files"), source = joinPath(dataDir(), "remove-source.png");
  const i64 lib = library("remove", folder);
  writeFile(source, pngOf(8, 8, "#996633"));
  // https://example.com/<sub>/<name> lands at <folder>/<sub>/<name>.png with its sidecar.
  useGalleryDl(joinPath(dataDir(), "gallery-dl-remove"), R"sh(if [ "$1" = "--version" ]; then echo 1.0.0; exit 0; fi
out="$3/${1#https://example.com/}.png"
mkdir -p "$(dirname "$out")"
cp ')sh" + source + R"sh(' "$out"
printf '%s' '{"category":"danbooru","id":1,"tag_string_artist":"david_revoy"}' > "$out.json"
echo "$out"
)sh");
  const auto items = enqueue(lib, folder, {"https://example.com/kept/a", "https://example.com/locked/b"});
  waitFor(items, "done");
  waitForScan();
  {
    Locked lock;
    CHECK_EQ(removeDownload(items[0], true), Json({{"deleted", 1}, {"failed", Json::array()}}));
  }
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM download_items WHERE id = ?", items[0]), 0);
  // The folder stays, empty, so the trashed file can still be restored into it.
  CHECK_EQ(namesIn(joinPath(folder, "kept")), Json::array());
  const i64 trashed = sqlOne("SELECT id FROM trash").get<i64>();
  {
    Locked lock;
    restoreFromTrash(trashed);
  }
  CHECK_EQ(namesIn(joinPath(folder, "kept")), Json({"a.png", "a.png.json"}));

  if (geteuid() == 0) return;  // root ignores the read-only bit
  const std::string locked = joinPath(folder, "locked");
  std::filesystem::permissions(P(locked), std::filesystem::perms(0555));
  Finally unlock([&] { std::filesystem::permissions(P(locked), std::filesystem::perms(0755)); });
  {
    Locked lock;
    const Json result = removeDownload(items[1], true);
    CHECK_EQ(result["deleted"], 0);
    CHECK_EQ(result["failed"].size(), 1);
    CHECK(startsWith(result["failed"][0]["error"].get<std::string>(), "Could not move to trash:"));
  }
  CHECK_EQ(namesIn(locked), Json({"b.png", "b.png.json"}));
}

TEST("an address the system refuses to pass on fails its own item, and the queue goes on") {
  const FakeGalleryDl fake("gallery-dl-refused");
  const auto items = enqueue(anyLibrary(), target(), {"https://example.com/" + std::string(200'000, 'a'), "https://example.com/next"});
  waitFor({items[1]}, "done");
  waitFor({items[0]}, "error");
  CHECK_EQ(fake.lines(".runs"), Json({"https://example.com/next"}));
}

TEST("downloading again keeps the list of files the item already saved") {
  const std::string folder = joinPath(dataDir(), "redo"), file = joinPath(folder, "x.png");
  makeDirs(folder);
  // Only the first run saves anything; the second finds it on disk and prints "# <path>".
  useGalleryDl(joinPath(dataDir(), "gallery-dl-redo"), "if [ \"$1\" = \"--version\" ]; then echo 1.0.0; exit 0; fi\nif [ -f '" + file + "' ]; then echo '# " + file +
                                                           "'; else echo x > '" + file + "'; echo '" + file + "'; fi\n");
  const auto items = enqueue(anyLibrary(), folder, {"https://example.com/redo"});
  waitFor(items, "done");
  {
    Locked lock;
    redoDownload(items[0]);
  }
  waitFor(items, "done");
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM download_logs WHERE item_id = ?", items[0]), 2);
  CHECK_EQ(sqlAll("SELECT path FROM download_files WHERE item_id = ?", items[0]), Json::array({{{"path", file}}}));
  CHECK_EQ(sqlOne("SELECT files_downloaded FROM download_items WHERE id = ?", items[0]), 1);
}

TEST("a running item can be paused, resumed and skipped, and one that fails says why") {
  const std::string gate = joinPath(dataDir(), "gate");
  useGalleryDl(joinPath(dataDir(), "gallery-dl-slow"), "if [ \"$1\" = \"--version\" ]; then echo 1.0.0; exit 0; fi\necho started\nif [ -f '" + gate +
                                                           "' ]; then echo '[error] no such post' >&2; exit 4; fi\nexec sleep 30\n");
  const auto items = enqueue(anyLibrary(), target(), {"https://example.com/slow"});
  const i64 id = items[0];
  const auto started = [&](i64 times) { waitUntil([&] { return db().count("SELECT COUNT(*) FROM download_logs WHERE item_id = ? AND line = 'started'", id) == times; }); };
  const auto act = [&](void (*action)(i64)) {
    Locked lock;
    action(id);
  };
  started(1);
  CHECK(!sqlOne("SELECT pid FROM download_items WHERE id = ?", id).is_null());
  act(pauseDownload);
  waitUntil([&] { return !db().getInt("SELECT pid FROM download_items WHERE id = ?", id); });
  CHECK_EQ(statusOf(id), "paused");
  act(resumeDownload);
  started(2);
  act(skipDownload);
  waitUntil([&] { return !db().getInt("SELECT pid FROM download_items WHERE id = ?", id); });
  CHECK_EQ(statusOf(id), "skipped");
  writeFile(gate, "");
  act(resumeDownload);
  waitFor(items, "error");
  CHECK_EQ(sqlOne("SELECT error_message FROM download_items WHERE id = ?", id), "[error] no such post");
}

TEST("batches over the API: folders, options and events") {
  static Api api({registerDownloaderRoutes, registerLibraryRoutes});
  useGalleryDl(joinPath(dataDir(), "gallery-dl-args"), "if [ \"$1\" = \"--version\" ]; then echo 1.0.0; exit 0; fi\nfor arg in \"$@\"; do echo \"$arg\"; done\n");
  const std::string folder = joinPath(dataDir(), "api", "new");
  const i64 lib = library("api"), other = library("other", joinPath(dataDir(), "taken"));
  const auto [form, type] = formWith("files", "../../../escaped.txt", "# Netscape HTTP Cookie File");
  const Reply uploaded = api.sendRaw("POST", "/api/downloader/cookies", type, form);
  CHECK_EQ(uploaded.status, 201);
  const Json cookie = uploaded.json()[0];
  const std::string stored = sqlOne("SELECT stored_path FROM download_cookies").get<std::string>();
  CHECK_EQ(cookie["filename"], "escaped.txt");
  CHECK_EQ(dirname(stored), app().downloaderCookiesDir);
  CHECK(exists(stored) && !exists(joinPath(app().downloaderDir, "escaped.txt")));

  Json body = {{"libraryId", lib}, {"folderPath", folder + "/."}, {"urls", {"https://example.com/z"}}, {"extraArgs", "--range \"1 - 3\""}, {"cookieFileId", cookie["id"]}};
  const Reply made = api.send("POST", "/api/downloader/batches", body);
  CHECK_EQ(made.status, 201);
  const Json batch = made.json(), item = batch["items"][0];
  CHECK_EQ(batch["folderPath"], folder);
  CHECK_EQ(item["status"], "queued");
  waitFor({item["id"].get<i64>()}, "done");
  Json lines = Json::array();
  const std::string logs = "/api/downloader/items/" + std::to_string(item["id"].get<i64>()) + "/logs";
  for (const auto& log : api.get(logs).json()) lines.push_back(log["line"]);
  CHECK_EQ(lines, Json({"https://example.com/z", "-d", folder, "--cookies", stored, "--ugoira", "gif", "--write-metadata", "--range", "1 - 3"}));
  CHECK_EQ(api.get(logs + "?after=" + std::to_string(api.get(logs).json()[8]["id"].get<i64>())).json().size(), 1);
  CHECK_EQ(api.get("/api/downloader/batches").json()[0]["items"][0]["status"], "done");
  CHECK_EQ(api.get("/api/downloader/resolve-path?path=" + encode(folder + "/deeper")).json()["library"]["id"], lib);
  CHECK_EQ(api.get("/api/downloader/resolve-path?path=" + encode("/nowhere")).json(), Json({{"library", nullptr}}));
  CHECK_EQ(api.get("/api/downloader/status").json()["version"], "1.0.0");
  CHECK_EQ(api.send("POST", "/api/downloader/install").status, 409);

  body["folderPath"] = joinPath(dataDir(), "taken", "inside");
  CHECK_EQ(api.send("POST", "/api/downloader/batches", body).status, 409);
  body["libraryId"] = other;
  body["cookieFileId"] = 999;
  CHECK_EQ(api.send("POST", "/api/downloader/batches", body).json(), Json({{"error", "Cookie file not found"}}));
  body["libraryId"] = 999;
  CHECK_EQ(api.send("POST", "/api/downloader/batches", body).status, 404);
  body["urls"] = {""};
  CHECK_EQ(api.send("POST", "/api/downloader/batches", body).status, 400);

  CHECK_EQ(api.send("POST", "/api/downloader/items/999999/pause").json(), Json({{"error", "Item not found"}}));
  CHECK_EQ(api.send("DELETE", "/api/downloader/items/999999").status, 404);
  CHECK_EQ(api.send("DELETE", "/api/downloader/items/" + std::to_string(item["id"].get<i64>())).json(), Json::parse(R"({"ok":true,"deleted":0,"failed":[]})"));
  CHECK_EQ(api.send("DELETE", "/api/downloader/cookies/" + std::to_string(cookie["id"].get<i64>())).status, 200);
  CHECK(!exists(stored));
  waitForScan();
}

#endif

TEST("arguments are split the way a shell splits them") {
  CHECK_EQ(parseShellArgs("  -o a=b\t--range=\"1 - 5\" '' x'y z'\"w\" "), Json({"-o", "a=b", "--range=1 - 5", "", "xy zw"}));
  CHECK_EQ(parseShellArgs("a \"b c"), Json({"a", "b c"}));
  CHECK_EQ(parseShellArgs(" "), Json::array());
}
