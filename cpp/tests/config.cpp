#include "app/configFile.hpp"

#include <map>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "app/limits.hpp"
#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
const NoApp noApp(__FILE__);
using Vars = std::map<std::string, std::string>;

struct Scratch {
  std::string dir = makeTempDir("config-", dataDir());
  std::string file = joinPath(dir, "sakuya.config.json");
  Scratch() = default;
  explicit Scratch(const Json& config) { writeFile(file, dump(config)); }
  LoadedConfig load(Vars vars = {}, bool create = false) const {
    vars["SAKUYA_CONFIG"] = file;
    return loadConfig(create, [vars](const char* name) {
      const auto it = vars.find(name);
      return it == vars.end() ? std::nullopt : std::optional(it->second);
    });
  }
};
bool anyHas(const std::vector<std::string>& lines, std::string_view text) {
  return std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return contains(line, text); });
}
constexpr i64 GiB = 1024 * 1024 * 1024;
}  // namespace

TEST("no file reads as the defaults, and is written only when asked, as the example says") {
  Scratch s;
  CHECK_EQ(s.load().config.port, 3777);
  CHECK(!exists(s.file));
  CHECK(contains(s.load({}, true).created.value_or(""), "with the defaults"));
  CHECK(!s.load({}, true).created);
  CHECK_EQ(readFile(s.file), readFile(joinPath(rootDir(), "sakuya.config.example.json")));
#ifndef _WIN32
  CHECK_EQ(statFile(s.file)->mode & 0777, 0600);
#endif
}

TEST("a partial file keeps the defaults, and paths are relative to the file") {
  const Scratch s({{"server", {{"port", 4000}, {"dataDir", "my-data"}}}, {"limits", {{"memory", "1.5g"}}}});
  const Config c = s.load().config;
  CHECK_EQ(Json({c.port, c.host, *c.memory, *c.dataDir}), Json({4000, "127.0.0.1", GiB * 3 / 2, joinPath(s.dir, "my-data")}));
}

TEST("a malformed value is an error that names the setting") {
  for (const auto& [config, key] : std::vector<std::pair<Json, std::string>>{{{{"server", {{"port", "eighty"}}}}, "server.port"},
                                                                           {{{"server", {{"port", 70000}}}}, "server.port"},
                                                                           {{{"auth", {{"enabled", "yes"}}}}, "auth.enabled"},
                                                                           {{{"limits", {{"cpus", 0}}}}, "limits.cpus"},
                                                                           {{{"limits", {{"memory", "lots"}}}}, "limits.memory"},
                                                                           {{{"server", "nope"}}, "server"}}) {
    std::string message;
    try {
      Scratch(config).load();
    } catch (const ConfigError& err) {
      message = err.what();
    }
    CHECK(contains(message, key));
  }
  Scratch s;
  writeFile(s.file, "{ \"server\": { \"port\": 3777, } }");
  CHECK_THROWS(s.load(), "sakuya.config.json");
}

TEST("a byte order mark is no syntax error, and unknown settings only warn") {
  Scratch s;
  writeFile(s.file, "\xEF\xBB\xBF{ \"server\": { \"port\": 4000 } }");
  CHECK_EQ(s.load().config.port, 4000);
  writeAuthConfig(s.file, true, "pw");
  CHECK_EQ(s.load().config.port, 4000);
  CHECK(s.load().config.authEnabled);
  const auto warnings = Scratch({{"$schema", "x"}, {"server", {{"prot", 1}}}, {"extra", true}}).load().warnings;
  CHECK(anyHas(warnings, "\"server.prot\"") && anyHas(warnings, "\"extra\"") && !anyHas(warnings, "$schema"));
}

TEST("login off warns when a password is set or the network can reach the server") {
  const auto warnings = Scratch({{"server", {{"host", "0.0.0.0"}}}, {"auth", {{"secret", "pw"}}}}).load().warnings;
  CHECK(anyHas(warnings, "auth.secret is set") && anyHas(warnings, "anyone on your network"));
  CHECK_EQ(Scratch(Json::object()).load().warnings, Json::array());
}

#ifndef _WIN32
TEST("saving the password keeps a link a link, and the file private") {
  Scratch s;
  const std::string real = joinPath(s.dir, "real.json");
  writeFile(real, "{}");
  chmod(real.c_str(), 0644);
  CHECK(symlink(real.c_str(), s.file.c_str()) == 0);
  writeAuthConfig(s.file, true, "pw");
  CHECK(statFile(s.file, true)->isLink);
  CHECK_EQ(statFile(real)->mode & 0777, 0600);
  CHECK_EQ(s.load().config.authSecret, "pw");
}
#endif

TEST("outside Docker the environment is ignored, and said to be") {
  const auto loaded = Scratch({{"server", {{"port", 4000}}}}).load({{"SAKUYA_PORT", "5000"}, {"PORT", "6000"}, {"SAKUYA_MAX_CPUS", "1"}});
  CHECK_EQ(loaded.config.port, 4000);
  CHECK(!loaded.config.cpus);
  CHECK(anyHas(loaded.warnings, "SAKUYA_PORT"));
}

TEST("inside the image it overrides the file, with the same checks, and no file is written") {
  const Scratch s({{"server", {{"port", 4000}, {"dataDir", "/home/me/.sakuya"}}}, {"auth", {{"secret", "pw"}}}});
  Vars env = {{"SAKUYA_DOCKER", "1"}, {"SAKUYA_PORT", "3777"}, {"SAKUYA_HOST", "0.0.0.0"}, {"SAKUYA_DATA_DIR", "/data"}, {"SAKUYA_AUTH_ENABLED", "true"}};
  const auto loaded = s.load(env);
  const Config& c = loaded.config;
  CHECK_EQ(Json({c.port, c.host, c.authEnabled, c.authSecret}), Json({3777, "0.0.0.0", true, "pw"}));
  CHECK_EQ(*c.dataDir, resolvePath("/data"));
  CHECK_EQ(loaded.warnings, Json::array());
  for (const auto& [value, on] : std::vector<std::pair<std::string, bool>>{{"1", true}, {"TRUE", true}, {" yes ", true}, {"0", false}, {"No", false}}) {
    env["SAKUYA_AUTH_ENABLED"] = env["SAKUYA_HTTPS"] = value;
    CHECK_EQ(Json({s.load(env).config.authEnabled, s.load(env).config.https}), Json({on, on}));
  }
  env["SAKUYA_AUTH_ENABLED"] = "enabled";
  CHECK_THROWS(s.load(env), "must be true or false");
  CHECK_THROWS(s.load({{"SAKUYA_DOCKER", "1"}, {"SAKUYA_MAX_MEMORY", "lots"}}), "limits.memory");
  Scratch empty;
  empty.load({{"SAKUYA_DOCKER", "1"}}, true);
  CHECK(!exists(empty.file));
}

TEST("a login switched on the old way never becomes a server that is open") {
  const Scratch s(Json::object());
  CHECK_THROWS(s.load({{"AUTH_ENABLED", "1"}}), "auth.enabled");
  CHECK_THROWS(s.load({{"SAKUYA_DOCKER", "1"}, {"AUTH_ENABLED", "true"}}), "SAKUYA_AUTH_ENABLED");
  CHECK(Scratch({{"auth", {{"enabled", true}, {"secret", "pw"}}}}).load({{"AUTH_ENABLED", "true"}}).config.authEnabled);
}

TEST("a first start takes over an old .env, and never rewrites a file that is there") {
  Scratch s;
  writeFile(joinPath(s.dir, ".env"), "PORT=4000\nSAKUYA_MAX_CPUS=2\n");
  makeDirs(joinPath(s.dir, "apps", "server"));
  writeFile(joinPath(s.dir, "apps", "server", ".env"), "AUTH_ENABLED=true\nAUTH_SECRET=\"hunter2\"\nPORT=4100\n");
  const auto loaded = s.load({}, true);
  CHECK(contains(*loaded.created, ".env"));
  CHECK_EQ(Json({loaded.config.port, loaded.config.authSecret, *loaded.config.cpus}), Json({4100, "hunter2", 2}));
  writeFile(s.file, "{}");
  CHECK_EQ(s.load({}, true).config.port, 3777);
}

TEST("sizes are what Docker's mem_limit accepts") {
  CHECK_EQ(*parseMemory("2g"), 2 * GiB);
  CHECK_EQ(*parseMemory("2GB"), 2 * GiB);
  CHECK_EQ(*parseMemory("512m"), GiB / 2);
  CHECK_EQ(*parseMemory("1024"), 1024);
  CHECK_EQ(*parseMemory(1024), 1024);
  for (const Json& bad : {Json(nullptr), Json(""), Json("lots"), Json("2x"), Json("-2g"), Json(0)}) CHECK(!parseMemory(bad));
}

TEST("limits: what each part may use for a number of cores") {
  auto of = [](std::optional<double> cpus) {
    const Limits l = resolveLimits(cpus);
    return Json({l.jobConcurrency, orNull(l.ffmpegThreads), l.onnxIntraOpThreads, l.onnxInterOpThreads, orNull(l.imageThreads)});
  };
  CHECK_EQ(of({}), Json({2, nullptr, 2, 1, nullptr}));
  CHECK_EQ(of(2), Json({2, 1, 2, 1, 2}));
  CHECK_EQ(of(4), Json({4, 1, 4, 1, 4}));
  CHECK_EQ(of(0.5), Json({1, 1, 1, 1, 1}));
}

TEST("limits: the log line says what is enforced, not what was asked for") {
  auto line = [](std::optional<double> cpus, std::optional<i64> asked, std::optional<i64> enforced) {
    return describeLimits({resolveLimits(cpus), "config", asked, enforced});
  };
  CHECK_EQ(line({}, {}, {}), "");
  CHECK_EQ(line(2, {}, {}), "Limits: 2 CPUs (config) -> 2 concurrent jobs, ffmpeg 1, onnx 2/1, libvips 2");
  CHECK(contains(line({}, 2 * GiB, {}), "NOT enforced"));
  CHECK(contains(line({}, 2 * GiB, 3 * GiB), "3.0 GiB"));
  CHECK_EQ(line({}, 2 * GiB, 2 * GiB), "Limits: memory capped at 2.0 GiB");
  CHECK(!contains(line({}, 1'000'000'000, 999'997'440), "NOT"));
  CHECK_EQ(line({}, {}, 3 * GiB), "Limits: memory capped at 3.0 GiB");
}

TEST("isUnder: the folder itself and what is beneath it") {
  const std::string root(1, SEP), a = joinPath(root, "media", "a");
  CHECK(isUnder(a, a) && isUnder(joinPath(a, "b.png"), a) && isUnder(joinPath(root, "x.png"), root));
  CHECK(!isUnder(joinPath(root, "media", "ab", "c.png"), a) && !isUnder(joinPath(root, "media", "b.png"), a));
}

TEST("the version is the one of the newest release notes") {
  std::vector<int> newest;
  // Not there when the tests run away from the source, as the Windows ones do.
  const std::string notes = joinPath(rootDir(), "apps", "web", "src", "releases");
  if (!exists(notes)) return;
  for (const auto& entry : listDir(notes)) {
    std::vector<int> parts;
    CHECK(endsWith(entry.name, ".md"));
    for (const auto& part : split(entry.name.substr(0, entry.name.size() - 3), '.')) parts.push_back(std::stoi(part));
    newest = std::max(newest, parts);
  }
  CHECK_EQ(SAKUYA_VERSION, std::to_string(newest.at(0)) + "." + std::to_string(newest.at(1)) + "." + std::to_string(newest.at(2)));
}
