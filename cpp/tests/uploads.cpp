#include <thread>

#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

FFMPEG_SUITE

namespace {
Api& api() {
  static Api a({registerUploadRoutes});
  return a;
}
i64 library() {
  static const i64 id = addLibrary("uploads");
  return id;
}
Reply upload(const std::string& name, const std::string& body, i64 to = library()) {
  return api().sendRaw("POST", "/api/uploads/raw?libraryId=" + std::to_string(to) + "&name=" + encode(name), "application/octet-stream", body);
}
Json uploaded() { return namesIn(app().uploadsDir); }
Json receiving() { return namesIn(app().tempDir); }
}  // namespace

TEST("a raw upload is stored byte for byte inside the uploads folder and indexed") {
  const std::string png = pngOf(4, 4, "#ff0000");
  const Reply res = upload("../../a b.png", png);
  CHECK_EQ(res.status, 201);
  CHECK_EQ(res.json()["rejected"], Json::array());
  const Json row = sqlAll("SELECT * FROM media WHERE id = ?", res.json()["mediaIds"][0].get<i64>())[0];
  const std::string path = row["path"].get<std::string>();
  CHECK_EQ(dirname(path), app().uploadsDir);
  CHECK(endsWith(path, "-a b.png"));
  CHECK_EQ(readFile(path) == png, true);
  CHECK_EQ(Json({row["width"], row["source"], row["file_id"]}), Json({4, "upload", nullptr}));
}

TEST("a file that is no media is rejected and leaves nothing behind") {
  const std::string png = pngOf(4, 4, "#ff0000");
  const Json before = uploaded();
  CHECK_EQ(upload("notes.txt", png).json(), Json({{"mediaIds", Json::array()}, {"rejected", Json::array({"notes.txt"})}}));
  CHECK_EQ(upload("broken.png", std::string(10, '\0')).json(), Json({{"mediaIds", Json::array()}, {"rejected", Json::array({"broken.png"})}}));
  CHECK_EQ(upload("empty.png", "").json()["rejected"], Json::array({"empty.png"}));
  CHECK_EQ(upload("a.png", png, 999).status, 404);
  CHECK_EQ(upload("", png).status, 400);
  CHECK_EQ(uploaded(), before);
  CHECK_EQ(receiving(), Json::array());
}

TEST("an upload cut off halfway leaves no file and no media") {
  const Json before = uploaded();
  {
    // Says a megabyte, sends a little, and hangs up once the server is writing.
    httplib::Client client("127.0.0.1", api().port());
    client.Post("/api/uploads/raw?libraryId=" + std::to_string(library()) + "&name=cut.png", 1'000'000,
                [](std::size_t offset, std::size_t, httplib::DataSink& sink) {
                  if (!offset) return sink.write("some of it", 10);
                  waitUntil([] { return !receiving().empty(); });
                  CHECK_EQ(receiving().size(), 1);
                  return false;
                },
                "application/octet-stream");
  }
  waitUntil([] { return receiving().empty(); });
  CHECK_EQ(uploaded(), before);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM media WHERE filename LIKE '%cut.png'"), 0);
}

TEST("a form takes several files, and says which it could not use") {
  const std::string png = pngOf(6, 6, "#00ff00"), mark = "----x";
  const auto form = [&](const std::string& libraryId, const std::vector<std::pair<std::string, std::string>>& files) {
    std::string body = "--" + mark + "\r\nContent-Disposition: form-data; name=\"libraryId\"\r\n\r\n" + libraryId + "\r\n";
    for (const auto& [name, data] : files)
      body += "--" + mark + "\r\nContent-Disposition: form-data; name=\"files\"; filename=\"" + name + "\"\r\nContent-Type: image/png\r\n\r\n" + data + "\r\n";
    return api().sendRaw("POST", "/api/uploads", "multipart/form-data; boundary=" + mark, body + "--" + mark + "--\r\n");
  };
  const std::string id = std::to_string(library());
  const Json before = uploaded();
  const Reply res = form(id, {{"one.png", png}, {"readme.txt", "x"}, {"bad.png", "x"}, {"two.PNG", png}});
  CHECK_EQ(res.status, 201);
  CHECK_EQ(res.json()["mediaIds"].size(), 2);
  CHECK_EQ(res.json()["rejected"], Json({"readme.txt", "bad.png"}));
  CHECK_EQ(uploaded().size(), before.size() + 2);
  CHECK_EQ(form("", {{"one.png", png}}).json(), Json({{"error", "libraryId is required"}}));
  CHECK_EQ(form("1.5", {{"one.png", png}}).status, 400);
  CHECK_EQ(form("999", {{"one.png", png}}).status, 404);
  CHECK_EQ(form(id, {}).json(), Json({{"error", "No files provided"}}));
  CHECK_EQ(receiving(), Json::array());
}

TEST("uploads at the same time under one name are all kept") {
  std::vector<std::thread> threads;
  std::atomic<int> stored = 0;
  const Json before = uploaded();
  std::vector<std::string> pictures;
  for (int i = 0; i < 6; i++) pictures.push_back(pngOf(8, 8, "#0" + std::to_string(i) + "0000"));
  library();
  for (int i = 0; i < 6; i++)
    threads.emplace_back([&, i] { stored += int(upload("same.png", pictures[std::size_t(i)]).json()["mediaIds"].size()); });
  for (auto& t : threads) t.join();
  CHECK_EQ(stored.load(), 6);
  CHECK_EQ(uploaded().size(), before.size() + 6);
}
