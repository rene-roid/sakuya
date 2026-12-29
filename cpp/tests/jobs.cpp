#include "app/jobs.hpp"

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {
Json start(const std::string& type, const std::string& label, JobFn fn, const std::string& key = "") {
  Locked lock;
  return enqueueJob(type, label, std::move(fn), {}, key);
}
const JobFn NOTHING = [](JobHandle&) { return std::string(); };
}  // namespace

TEST("the list is newest first and capped") {
  for (const char* label : {"first", "second", "third"}) start("cleanup", label, NOTHING);
  Locked lock;
  CHECK_EQ(pluck(listJobs(2), "label"), Json({"third", "second"}));
}

TEST("progress counts every finished item while a long one runs") {
  static bool finish = false;
  const i64 id = start("tag", "slow last", [](JobHandle& job) {
    const int failed = eachWithProgress(
        job, 4, [](std::size_t done, std::size_t) { return std::to_string(done); }, [](std::size_t) { return "failed"; },
        [](std::size_t i) {
          if (i == 1) throw std::runtime_error("one goes wrong");
          while (i == 3 && !finish) {
            Unlocked rest;
            sleepMs(5);
          }
        },
        4);
    return std::to_string(failed) + " failed";
  })["id"].get<i64>();
  waitUntil([&] { return db().count("SELECT progress FROM jobs WHERE id = ?", id) == 3; });
  {
    Locked lock;
    finish = true;
  }
  const Json job = waitForJob(id);
  CHECK_EQ(Json({job["status"], job["progress"], job["log"]}), Json({"done", 4, "1 failed"}));
}

TEST("a job that throws fails and frees its key; one still waiting under a key is used again") {
  const Json broken = start("tag", "throws", [](JobHandle&) -> std::string { throw std::runtime_error("no ids"); }, "tag:x");
  CHECK_EQ(waitForJob(broken["id"].get<i64>())["status"], "error");
  CHECK_EQ(waitForJob(start("tag", "after", NOTHING, "tag:x")["id"].get<i64>())["status"], "done");

  static bool go = false;
  const Json running = start("scan", "running", [](JobHandle&) {
    while (!go) {
      Unlocked rest;
      sleepMs(5);
    }
    return std::string();
  }, "scan:1");
  waitUntil([&] { return db().getText("SELECT status FROM jobs WHERE id = ?", running["id"].get<i64>()) == "running"; });
  const Json waiting = start("scan", "waiting", NOTHING, "scan:1");
  CHECK_EQ(start("scan", "again", NOTHING, "scan:1")["id"], waiting["id"]);
  CHECK(waiting["id"] != running["id"]);
  {
    Locked lock;
    go = true;
  }
  CHECK_EQ(waitForJob(waiting["id"].get<i64>())["status"], "done");
}
