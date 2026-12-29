#include "services/modelSession.hpp"

#include <mutex>

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

static const NoApp noApp(__FILE__);

namespace {

/** What happened, in order. Models go on threads of their own, maybe after the test: each holds a copy, all of one list. */
class Timeline {
 public:
  void add(std::string event) const {
    std::lock_guard guard(state_->mutex);
    state_->events.push_back(std::move(event));
  }
  std::vector<std::string> all() const {
    std::lock_guard guard(state_->mutex);
    return state_->events;
  }

 private:
  struct State {
    std::mutex mutex;
    std::vector<std::string> events;
  };
  std::shared_ptr<State> state_ = std::make_shared<State>();
};

class FakeModel : public Model {
 public:
  FakeModel(const Timeline& events, std::string name, int number) : events_(events), name_(std::move(name)), number(number) {}
  ~FakeModel() override { events_.add("release " + name_); }
  Tensor run(const Tensor&, const char*, const char*) override { return {{1}, {float(number)}}; }

 private:
  const Timeline events_;
  std::string name_;

 public:
  const int number;
};

ModelSessionOptions fake(const Timeline& events, i64 idleMs) {
  return {idleMs, [events, loads = std::make_shared<std::atomic<int>>(0)](const std::string& path) {
            const int n = ++*loads;
            events.add("load " + path + " #" + std::to_string(n));
            sleepMs(5);
            return std::make_shared<FakeModel>(events, path + " #" + std::to_string(n), n);
          }};
}
int numberOf(Model& model) { return int(model.run({}).values[0]); }
bool isLoaded(ModelSession& session) {
  Locked lock;
  return session.loaded();
}

}  // namespace

TEST("two sessions load and release on their own") {
  Timeline events;
  ModelSession a([] { return "a.onnx"; }, fake(events, 50)), b([] { return "b.onnx"; }, fake(events, 600));
  {
    Locked lock;
    CHECK_EQ(a.use(numberOf), 1);
    CHECK_EQ(b.use(numberOf), 1);
    CHECK(a.loaded() && b.loaded());
  }
  waitUntil([&] { return !a.loaded(); });
  CHECK(isLoaded(b));
  waitUntil([&] { return !b.loaded() && events.all().size() == 4; });
  CHECK_EQ(events.all(), Json({"load a.onnx #1", "load b.onnx #1", "release a.onnx #1", "release b.onnx #1"}));
}

TEST("callers at the same time share one load") {
  Timeline events;
  ModelSession m([] { return "m.onnx"; }, fake(events, 10'000));
  Locked lock;
  std::vector<int> numbers;
  inParallel(std::vector<std::function<void()>>(3, [&] { numbers.push_back(m.use(numberOf)); }));
  CHECK_EQ(numbers, Json({1, 1, 1}));
  CHECK_EQ(events.all(), Json({"load m.onnx #1"}));
}

TEST("is not released while a call is still running, and counts it in flight") {
  Timeline events;
  ModelSession m([] { return "m.onnx"; }, fake(events, 30));
  int during = 0;
  bool loaded = false;
  {
    Locked lock;
    m.use(numberOf);
    m.use([&](Model&) {
      sleepMs(150);
      Locked inside;
      during = m.inFlight();
      loaded = m.loaded();
      return 0;
    });
    CHECK_EQ(m.inFlight(), 0);
  }
  CHECK_EQ(during, 1);
  CHECK(loaded);
  waitUntil([&] { return !m.loaded() && events.all().size() == 2; });
  CHECK_EQ(events.all(), Json({"load m.onnx #1", "release m.onnx #1"}));
}

TEST("released in the middle of a call, the model goes when the call ends and the next one loads again") {
  Timeline events;
  ModelSession m([] { return "m.onnx"; }, fake(events, 10'000));
  Locked lock;
  m.use([&](Model& model) {
    {
      Locked inside;
      m.release();
    }
    sleepMs(50);
    CHECK_EQ(events.all().size(), 1);
    return numberOf(model);
  });
  CHECK_EQ(m.use(numberOf), 2);
  CHECK_EQ(events.all(), Json({"load m.onnx #1", "release m.onnx #1", "load m.onnx #2"}));
}

TEST("a failed load does not stick, and the path is asked for at each load") {
  Timeline events;
  std::string path = "broken.onnx";
  int attempts = 0;
  ModelSession m([&] { return path; }, {10'000, [&](const std::string& p) -> ModelPtr {
                                          attempts++;
                                          if (p == "broken.onnx") throw std::runtime_error("bad model");
                                          return std::make_shared<FakeModel>(events, p, 7);
                                        }});
  Locked lock;
  CHECK_THROWS(m.use(numberOf), "bad model");
  CHECK(!m.loaded());
  path = "good.onnx";
  CHECK_EQ(m.use(numberOf), 7);
  CHECK_EQ(attempts, 2);
}
