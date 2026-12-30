#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
const Setup setup(__FILE__, [](Json& config) {
  config["auth"] = {{"enabled", true}, {"secret", "backup auth secret"}};
  setEnv("SAKUYA_DESKTOP_TOKEN", "desktop-launch-token");
});
Api& api() {
  static Api a({registerBackupRoutes});
  return a;
}
Reply start(const Api::Headers& headers) { return api().send("POST", "/api/backups", nullptr, headers); }
}  // namespace

TEST("starting or listing backups without a session is refused, and so is a wrong desktop token") {
  CHECK_EQ(start({}).status, 401);
  CHECK_EQ(api().get("/api/backups").status, 401);
  CHECK_EQ(start({{"X-Sakuya-Desktop-Token", "desktop-launch-tokeX"}}).status, 401);
}

TEST("a session and the desktop token can both start one") {
  const Reply login = api().send("POST", "/api/auth/login", {{"secret", "backup auth secret"}});
  const Reply withSession = start({{"Cookie", split(login.header("set-cookie"), ';')[0]}});
  CHECK_EQ(withSession.status, 202);
  CHECK_EQ(withSession.json()["type"], "backup");
  const Reply withToken = start({{"X-Sakuya-Desktop-Token", "desktop-launch-token"}});
  CHECK_EQ(withToken.status, 202);
  waitForJob(withToken.json()["id"].get<i64>());
}
