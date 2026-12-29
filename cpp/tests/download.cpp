#include "services/download.hpp"

#include <httplib.h>

#include "core/paths.hpp"
#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

static const NoApp noApp(__FILE__);

namespace {

const std::string& payload() {
  static const std::string bytes = [] {
    std::string s(3 * 1024 * 1024, '\0');
    for (std::size_t i = 0; i < s.size(); i++) s[i] = char(i % 251);
    return s;
  }();
  return bytes;
}

std::string url(const std::string& path) {
  static const int port = [] {
    auto& server = *new httplib::Server;
    server.Get("/file", [](const httplib::Request&, httplib::Response& res) { res.set_content(payload(), "application/octet-stream"); });
    server.Get("/moved", [](const httplib::Request&, httplib::Response& res) { res.set_redirect("/file"); });
    server.Get("/empty", [](const httplib::Request&, httplib::Response& res) { res.set_content("", "text/plain"); });
    server.Get("/elsewhere", [](const httplib::Request&, httplib::Response& res) { res.set_redirect("file:///etc/hostname"); });
    server.Get("/chunked", [](const httplib::Request&, httplib::Response& res) {
      res.set_chunked_content_provider("application/octet-stream", [](std::size_t, httplib::DataSink& sink) {
        sink.write("\r\n\r\nhalf ", 9);
        sink.write("and half", 8);
        sink.done();
        return true;
      });
    });
    // Says how much is coming and hangs up in the middle.
    server.Get("/short", [](const httplib::Request&, httplib::Response& res) {
      res.set_content_provider(1000, "application/octet-stream", [](std::size_t offset, std::size_t, httplib::DataSink& sink) {
        if (offset) return false;
        return sink.write(payload().data(), 500);
      });
    });
    const int bound = server.bind_to_any_port("127.0.0.1");
    std::thread([&server] { server.listen_after_bind(); }).detach();
    return bound;
  }();
  return "http://127.0.0.1:" + std::to_string(port) + path;
}
std::string at(const std::string& name) { return joinPath(dataDir(), name); }
void nothing(i64, i64) {}

}  // namespace

TEST("stores the body and reports progress up to the total") {
  std::vector<std::pair<i64, i64>> progress;
  downloadFile(url("/file"), at("model.onnx"), [&](i64 received, i64 total) { progress.emplace_back(received, total); });
  CHECK(readFile(at("model.onnx")) == payload());
  CHECK_EQ(progress.back(), Json({payload().size(), payload().size()}));
  CHECK(!exists(at("model.onnx.part")));
}

TEST("follows a redirect") {
  downloadFile(url("/moved"), at("moved.bin"), nothing);
  CHECK(readFile(at("moved.bin")) == payload());
}

TEST("a body without a length, or with nothing in it") {
  i64 lastTotal = -1;
  downloadFile(url("/chunked"), at("chunked.bin"), [&](i64, i64 total) { lastTotal = total; });
  CHECK_EQ(readFile(at("chunked.bin")), "\r\n\r\nhalf and half");
  CHECK_EQ(lastTotal, 0);
  downloadFile(url("/empty"), at("empty.bin"), nothing);
  CHECK_EQ(readFile(at("empty.bin")), "");
}

TEST("an error status throws and writes nothing") {
  CHECK_THROWS(downloadFile(url("/nope"), at("gone.bin"), nothing), "Download failed (404)");
  CHECK(!exists(at("gone.bin")) && !exists(at("gone.bin.part")));
}

TEST("a download that is cut short throws and leaves nothing behind") {
  CHECK_THROWS(downloadFile(url("/short"), at("short.bin"), nothing), "Download failed");
  CHECK(!exists(at("short.bin")) && !exists(at("short.bin.part")));
}

TEST("a destination that cannot be written throws") {
  CHECK_THROWS(downloadFile(url("/file"), joinPath(dataDir(), "no-such-dir", "model.onnx"), nothing), "Could not write");
}

TEST("only the web, also after a redirect, and never an option for curl") {
  CHECK_THROWS(downloadFile("file:///etc/hostname", at("local.bin"), nothing), "Not a web address");
  CHECK_THROWS(downloadFile("--version", at("local.bin"), nothing), "Not a web address");
  CHECK_THROWS(downloadFile(url("/elsewhere"), at("local.bin"), nothing), "Download failed");
  CHECK(!exists(at("local.bin")));
}

TEST("a server that isn't there is named in the error") {
  CHECK_THROWS(downloadFile("http://127.0.0.1:9/x", at("none.bin"), nothing), "Download failed for http://127.0.0.1:9/x: curl: (7)");
}
