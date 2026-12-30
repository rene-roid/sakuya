#include "app/auth.hpp"
#include "core/crypto.hpp"
#include "helpers.hpp"
#include "routes/routes.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
const std::string FIRST = "correct horse battery staple";
constexpr i64 DAY = 86'400'000;
const Setup setup(__FILE__, [](Json& config) { config["auth"] = {{"enabled", true}, {"secret", FIRST}}; });

Api& api() {
  static Api a({registerMediaRoutes});
  return a;
}
Reply login(const std::string& secret) { return api().send("POST", "/api/auth/login", {{"secret", secret}}); }
std::string cookieOf(const Reply& reply) { return split(reply.header("set-cookie"), ';')[0]; }
int listWith(const std::string& cookie) { return api().get("/api/media", {{"Cookie", cookie}}).status; }
Json savedAuth() { return Json::parse(readFile(app().configFile))["auth"]; }
std::string cookie;
Reply post(const char* path, const Json& body) { return api().send("POST", path, body, {{"Cookie", cookie}}); }
}  // namespace

TEST("a token verifies, doesn't hold the password, and can't be altered or outlive its month") {
  Locked lock;
  const std::string token = issueToken();
  CHECK(verifyToken(token));
  CHECK(!contains(token, FIRST));
  CHECK(!verifyToken(issueToken(nowMs() - 40 * DAY)));
  CHECK(!verifyToken(std::to_string(nowMs() + 999 * DAY) + token.substr(token.find('.'))));
  const std::string expiry = std::to_string(nowMs() + DAY);
  CHECK(!verifyToken(expiry + "." + hmacSha256Hex("wrong secret", expiry)));
  for (const auto& bad : {std::string(), std::string("nonsense"), std::string("."), std::string("abc.def"), expiry + ".", "." + std::string(64, '0'), FIRST})
    CHECK(!verifyToken(bad));
}

TEST("everything but health is closed until login") {
  CHECK_EQ(api().get("/api/media").status, 401);
  CHECK_EQ(api().get("/api/health").status, 200);
  const auto wrong = login("hunter2");
  CHECK_EQ(wrong.status, 401);
  CHECK_EQ(wrong.header("set-cookie"), "");
  const auto right = login(FIRST);
  CHECK_EQ(right.status, 200);
  CHECK(contains(right.header("set-cookie"), "HttpOnly"));
  CHECK(!contains(right.header("set-cookie"), FIRST));
  cookie = cookieOf(right);
  CHECK_EQ(listWith(cookie), 200);
  CHECK_EQ(listWith("sakuya_auth=" + encode(FIRST)), 401);
}

TEST("changing the password needs the current one, saves it, and ends other sessions") {
  CHECK_EQ(api().get("/api/auth/settings").status, 401);
  CHECK_EQ(api().get("/api/auth/settings", {{"Cookie", cookie}}).json(),
           Json({{"enabled", true}, {"configFile", app().configFile}, {"docker", false}, {"lockedReason", nullptr}}));
  CHECK_EQ(post("/api/auth/password", {{"next", "whatever"}}).status, 403);
  CHECK_EQ(post("/api/auth/password", {{"current", "nope"}, {"next", "whatever"}}).status, 403);
  CHECK_EQ(post("/api/auth/password", {{"current", FIRST}, {"next", "   "}}).status, 400);
  CHECK_EQ(savedAuth()["secret"], FIRST);

  const std::string before = cookie;
  const auto res = post("/api/auth/password", {{"current", FIRST}, {"next", "second password"}});
  CHECK_EQ(res.status, 200);
  cookie = cookieOf(res);
  CHECK_EQ(savedAuth(), Json({{"enabled", true}, {"secret", "second password"}}));
  CHECK_EQ(Json::parse(readFile(app().configFile))["server"]["dataDir"], dataDir());
  CHECK_EQ(listWith(cookie), 200);
  CHECK_EQ(listWith(before), 401);
}

TEST("login can be turned off with the password, and on again without one") {
  setEnv("AUTH_ENABLED", "true");
  const auto refused = post("/api/auth/disable", {{"current", "second password"}});
  setEnv("AUTH_ENABLED", "");
  CHECK_EQ(refused.status, 409);
  CHECK(contains(refused.json()["error"].get<std::string>(), "AUTH_ENABLED"));
  CHECK_EQ(post("/api/auth/disable", {{"current", FIRST}}).status, 403);
  CHECK_EQ(post("/api/auth/disable", {{"current", "second password"}}).status, 200);
  CHECK_EQ(savedAuth(), Json({{"enabled", false}, {"secret", ""}}));
  CHECK_EQ(api().get("/api/media").status, 200);
  CHECK_EQ(api().send("POST", "/api/auth/password", {{"next", "third password"}}).status, 200);
  CHECK_EQ(api().get("/api/media").status, 401);
}

TEST("a hand edit of the file applies, a broken or missing file changes nothing") {
  auto write = [](const Json& auth) {
    Json file = Json::parse(readFile(app().configFile));
    file["auth"] = auth;
    writeFile(app().configFile, dump(file, 2));
  };
  auto secret = [] {
    Locked lock;
    reloadAuth();
    return app().config.authSecret;
  };
  write({{"enabled", true}, {"secret", "edited by hand"}});
  CHECK_EQ(secret(), "edited by hand");
  const std::string good = readFile(app().configFile);
  writeFile(app().configFile, "{ \"auth\": { \"enabled\": tr");
  CHECK_EQ(secret(), "edited by hand");
  writeFile(app().configFile, good);
  write({{"enabled", true}, {"secret", ""}});
  CHECK_EQ(secret(), "edited by hand");
  removeAll(app().configFile);
  CHECK_EQ(secret(), "edited by hand");
  writeFile(app().configFile, good);

  watchConfigFile();
  write({{"enabled", true}, {"secret", "watched for"}});
  waitUntil([] { return app().config.authSecret == "watched for"; });

  write({{"enabled", false}, {"secret", ""}});
  secret();
  writeFile(app().configFile, "{ broken");
  CHECK_EQ(api().send("POST", "/api/auth/password", {{"next", "never saved"}}).status, 500);
  CHECK_EQ(readFile(app().configFile), "{ broken");
}

// Last: it uses up the attempts.
TEST("logins are limited, for the right password too") {
  {
    Locked lock;
    app().config.authEnabled = true;
    app().config.authSecret = FIRST;
  }
  auto res = login("guess");
  for (int i = 0; i < 10 && res.status != 429; i++) res = login("guess");
  CHECK_EQ(res.status, 429);
  CHECK_EQ(res.json(), Json({{"error", "Too many attempts, please try again later"}}));
  CHECK_EQ(login(FIRST).status, 429);
}
