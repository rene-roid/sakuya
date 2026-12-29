#include "files.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Api& api() {
  static Api a({registerMediaRoutes});
  return a;
}
std::string video() {
  static const i64 id = addMedia(addLibrary("progress"), "/nowhere/progress.mp4", {.type = "video", .size = 100});
  return "/api/media/" + std::to_string(id);
}
int patch(const Json& body) { return api().send("PATCH", video() + "/progress", body).status; }
Json seen(const char* key) { return api().get(video()).json()[key]; }
}  // namespace

TEST("opening an item again counts a view without touching its resume point") {
  CHECK_EQ(patch({{"progress", 0.6}}), 200);
  CHECK_EQ(patch({{"view", true}}), 200);
  CHECK_EQ(Json({seen("viewProgress"), seen("viewCount")}), Json({0.6, 1}));
}

TEST("dwell time alone leaves the resume point alone") {
  patch({{"progress", 0.4}});
  CHECK_EQ(patch({{"dwellDelta", 5}}), 200);
  CHECK_EQ(Json({seen("viewProgress"), seen("dwellSeconds")}), Json({0.4, 5}));
}
