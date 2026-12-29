#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "core/events.hpp"
#include "core/lock.hpp"

namespace sakuya {

/** What goes into a model or comes out of it: `values`, or `ids` for a text model's tokens. */
struct Tensor {
  std::vector<i64> shape;
  std::vector<float> values;
  std::vector<i64> ids = {};
};

/** A model in memory. `run` may be called from several threads, never holding the app lock. */
class Model {
 public:
  virtual ~Model() = default;
  /** The names are those in the model file; null is its first input or output. */
  virtual Tensor run(const Tensor& input, const char* inputName = nullptr, const char* outputName = nullptr) = 0;
};
using ModelPtr = std::shared_ptr<Model>;

/** Opens an .onnx file with onnxruntime, with as many threads as the limits allow. Slow: not under the lock. */
ModelPtr loadOnnx(const std::string& path);

struct ModelSessionOptions {
  /** How long it may sit unused before its memory is freed. */
  i64 idleMs = 60'000;
  /** Tests open something else here. Called without the lock. */
  std::function<ModelPtr(const std::string& path)> load = loadOnnx;
};

/**
 * A model loaded on first use and freed once nothing has used it for a while. Inference comes in bursts
 * (after a scan, an upload) and a loaded model holds hundreds of MB, so it goes between bursts; the next use
 * loads it again in a second or two. Callers at the same time share one copy.
 *
 * All of it is called holding the app lock.
 */
class ModelSession {
 public:
  /** `path` is asked for at each load, so a change of model only needs `release`. */
  explicit ModelSession(std::function<std::string()> path, ModelSessionOptions options = {});
  ~ModelSession();
  ModelSession(const ModelSession&) = delete;

  /** Runs `fn(model)` without the lock, loading the model first if needed. Not freed while a call runs. */
  template <class Fn>
  auto use(Fn fn) -> std::invoke_result_t<Fn, Model&> {
    inFlight_++;
    Finally ended([this] {
      inFlight_--;
      releaseLater();
    });
    const ModelPtr model = get();
    Unlocked others;
    return fn(*model);
  }
  /** Free the memory now, or as soon as the calls still running end. A later `use` loads again. */
  void release();
  int inFlight() const { return inFlight_; }
  bool loaded() const { return current_ != nullptr; }

 private:
  struct Loading {
    bool done = false;
    ModelPtr model;
    std::exception_ptr error;
    Signal ready;
  };
  ModelPtr get();
  void releaseLater();

  std::function<std::string()> path_;
  ModelSessionOptions options_;
  std::shared_ptr<Loading> current_;
  TimerId idle_ = 0;
  int inFlight_ = 0;
};

}  // namespace sakuya
