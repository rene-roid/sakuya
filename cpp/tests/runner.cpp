#include <httplib.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

#include "app/config.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "services/media_files.hpp"
#include "test.hpp"

namespace sakuya::test {
namespace {

struct Suite {
  std::vector<std::pair<const char*, void (*)()>> tests;
  std::vector<std::function<void(Json&)>> setup;
  bool openApp = true;
};
std::map<std::string, Suite>& suites() {
  static std::map<std::string, Suite> all;
  return all;
}
std::string suiteName(const char* file) {
  std::string name = basename(file);
  return name.substr(0, name.rfind('.'));
}
std::string folder;

int runSuite(const std::string& name, const std::string& filter) {
  Suite& suite = suites().at(name);
  folder = makeTempDir("sakuya-" + name + "-");
  Finally cleanUp([] { removeAll(folder); });
  Json config = {{"server", {{"dataDir", folder}}}};
  setEnv("SAKUYA_CONFIG", joinPath(folder, "sakuya.config.json"));
  for (const auto& fn : suite.setup) fn(config);
  if (suite.openApp) {
    writeFile(joinPath(folder, "sakuya.config.json"), dump(config));
    openApp("sakuya_tests");
  }
  int failed = 0, ran = 0;
  for (const auto& [test, fn] : suite.tests) {
    if (!filter.empty() && !contains(test, filter)) continue;
    ran++;
    std::string error;
    const i64 started = nowMs();
    try {
      fn();
    } catch (const Failure& f) {
      error = f.message;
    } catch (const std::exception& err) {
      error = std::string("threw: ") + err.what();
    }
    if (!error.empty()) failed++;
    std::printf("%s %s: %s (%lld ms)%s%s\n", error.empty() ? "ok  " : "FAIL", name.c_str(), test, (long long)(nowMs() - started),
                error.empty() ? "" : "\n    ", error.c_str());
    std::fflush(stdout);
  }
  std::printf("%s: %d ran, %d failed\n", name.c_str(), ran, failed);
  std::fflush(stdout);
  killChildren();
  return failed ? 1 : 0;
}

int runAll(const std::vector<std::string>& names) {
  std::mutex mutex;
  std::size_t next = 0;
  std::vector<std::string> bad;
  int ran = 0;
  auto worker = [&] {
    for (;;) {
      std::string name;
      {
        std::lock_guard lock(mutex);
        if (next == names.size()) return;
        name = names[next++];
      }
      const auto result = runProgram(executablePath(), {"--suite", name}, {.mergeStderr = true});
      std::lock_guard lock(mutex);
      for (const auto& line : split(result.out, '\n')) ran += startsWith(line, "ok  ") || startsWith(line, "FAIL");
      if (result.code) {
        bad.push_back(name);
        std::printf("%s\n--- %s ended with %d\n", result.out.c_str(), name.c_str(), result.code);
      }
    }
  };
  std::vector<std::thread> threads;
  for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency(), 1u, 4u); i++) threads.emplace_back(worker);
  for (auto& t : threads) t.join();
  std::printf("%d tests in %zu suites, %zu suites failed%s%s\n", ran, names.size(), bad.size(), bad.empty() ? "" : ": ", join(bad, ", ").c_str());
  return bad.empty() ? 0 : 1;
}

httplib::Headers headersOf(const Api::Headers& headers) {
  httplib::Headers out;
  for (const auto& [name, value] : headers) out.emplace(name, value);
  return out;
}
Reply replyOf(const httplib::Result& result) {
  if (!result) throw Failure{"no answer: " + httplib::to_string(result.error())};
  Reply reply{result->status, result->body, {}};
  for (const auto& [name, value] : result->headers) reply.headers.emplace_back(asciiLower(name), value);
  return reply;
}

}  // namespace

Register::Register(const char* file, const char* name, void (*fn)()) { suites()[suiteName(file)].tests.emplace_back(name, fn); }
Setup::Setup(const char* file, std::function<void(Json&)> fn) { suites()[suiteName(file)].setup.push_back(std::move(fn)); }
NoApp::NoApp(const char* file) { suites()[suiteName(file)].openApp = false; }

void fail(const char* file, int line, const std::string& message) {
  throw Failure{basename(file) + ":" + std::to_string(line) + ": " + message};
}
const std::string& dataDir() { return folder; }

std::string Reply::header(std::string_view name) const {
  for (const auto& [key, value] : headers)
    if (key == asciiLower(name)) return value;
  return "";
}
Json Reply::json() const {
  Json value = Json::parse(body, nullptr, false);
  if (value.is_discarded()) throw Failure{"not JSON (" + std::to_string(status) + "): " + body.substr(0, 300)};
  return value;
}

struct Api::Thread {
  std::thread thread;
};
Api::Api(const std::vector<void (*)(Router&)>& routes) : thread_(std::make_unique<Thread>()) {
  setUpRouter(server_.router);
  for (const auto add : routes) add(server_.router);
  port_ = server_.bind("127.0.0.1", 0);
  thread_->thread = std::thread([this] { server_.run(); });
}
Api::~Api() {
  server_.stop();
  thread_->thread.join();
}
std::string Api::url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port_) + path; }
Reply Api::get(const std::string& path, const Headers& headers) { return sendRaw("GET", path, "", "", headers); }
Reply Api::send(const std::string& method, const std::string& path, const Json& body, const Headers& headers) {
  return sendRaw(method, path, body.is_null() ? "" : "application/json", body.is_null() ? "" : dump(body), headers);
}
Reply Api::sendRaw(const std::string& method, const std::string& path, const std::string& contentType, const std::string& body, const Headers& headers) {
  httplib::Client client("127.0.0.1", port_);
  client.set_read_timeout(60);
  client.set_decompress(false);
  httplib::Request req;
  req.method = method;
  req.path = path;
  req.headers = headersOf(headers);
  if (!contentType.empty()) req.headers.emplace("Content-Type", contentType);
  req.body = body;
  return replyOf(client.send(req));
}

Json waitForJob(i64 id, i64 timeoutMs) {
  Json row;
  waitUntil([&] {
    auto rows = db().rows("SELECT * FROM jobs WHERE id = ?", id);
    if (rows.empty()) throw Failure{"no job " + std::to_string(id)};
    row = rows[0];
    return row["status"] == "done" || row["status"] == "error";
  }, timeoutMs);
  return row;
}
void waitUntil(const std::function<bool()>& ready, i64 timeoutMs) {
  const i64 deadline = nowMs() + timeoutMs;
  for (;;) {
    {
      Locked lock;
      if (ready()) return;
    }
    if (nowMs() > deadline) throw Failure{"still not ready after " + std::to_string(timeoutMs) + " ms"};
    sleepMs(5);
  }
}

std::string pngOf(int width, int height, const std::string& colour) {
  Pixels pixels{{}, width, height, 3};
  const unsigned long rgb = std::stoul(colour.substr(1), nullptr, 16);
  for (int i = 0; i < width * height; i++)
    for (const int shift : {16, 8, 0}) pixels.data.push_back(std::uint8_t(rgb >> shift));
  const std::string path = joinPath(folder, "png-of.png");
  Image::fromPixels(pixels).savePng(path);
  auto bytes = readFile(path);
  removeAll(path);
  return bytes;
}
bool makeVideo(const std::string& path, double seconds, const std::vector<std::string>& extraArgs) {
  std::vector<std::string> args = {"-v", "error", "-f", "lavfi", "-i", "testsrc=size=64x64:rate=10:duration=" + std::to_string(seconds)};
  args.insert(args.end(), extraArgs.begin(), extraArgs.end());
  args.insert(args.end(), {"-pix_fmt", "yuv420p", "-y", path});
  try {
    return runProgram(ffmpegPath(), args).code == 0;
  } catch (const std::exception&) {
    return false;
  }
}

int runTests(const std::vector<std::string>& args) {
  if (args.size() >= 2 && args[0] == "--suite") return runSuite(args[1], args.size() > 2 ? args[2] : "");
  std::vector<std::string> names;
  for (const auto& [name, _] : suites()) names.push_back(name);
  if (args.empty()) return runAll(names);
  for (const auto& arg : args)
    if (!suites().count(arg)) {
      if (args.size() == 2 && suites().count(args[0])) return runSuite(args[0], args[1]);
      std::printf("No suite \"%s\". There is: %s\n", arg.c_str(), join(names, ", ").c_str());
      return 1;
    }
  return args.size() == 1 ? runSuite(args[0], "") : runAll(args);
}

}  // namespace sakuya::test

int main(int argc, char** argv) {
  const int code = sakuya::test::runTests({argv + 1, argv + argc});
  std::fflush(stdout);
  // Threads of the server may still be waiting; nothing they hold matters now.
  std::_Exit(code);
}
