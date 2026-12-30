#include "services/modelSession.hpp"

#include <onnxruntime_cxx_api.h>

#include "app/config.hpp"
#include "core/image.hpp"
#include "core/paths.hpp"

namespace sakuya {
namespace {

Ort::Env& ortEnv() {
  // Never destroyed: a thread may still be inside a model while the process exits.
  static Ort::Env& env = *new Ort::Env(ORT_LOGGING_LEVEL_WARNING, "sakuya");
  return env;
}

class OnnxModel : public Model {
 public:
  explicit OnnxModel(const std::string& path) : session_(open(path)) {
    Ort::AllocatorWithDefaultOptions memory;
    input_ = session_.GetInputNameAllocated(0, memory).get();
    output_ = session_.GetOutputNameAllocated(0, memory).get();
  }

  Tensor run(const Tensor& in, const char* inputName, const char* outputName) override {
    static const Ort::MemoryInfo& cpu = *new Ort::MemoryInfo(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault));
    // onnxruntime only reads an input, but takes it without const.
    auto wrap = [&]<class T>(const std::vector<T>& data) {
      return Ort::Value::CreateTensor<T>(cpu, const_cast<T*>(data.data()), data.size(), in.shape.data(), in.shape.size());
    };
    const Ort::Value input = in.ids.empty() ? wrap(in.values) : wrap(in.ids);
    if (!inputName) inputName = input_.c_str();
    if (!outputName) outputName = output_.c_str();
    const auto out = session_.Run(Ort::RunOptions{nullptr}, &inputName, &input, 1, &outputName, 1);
    const auto info = out[0].GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) throw std::runtime_error("the model's output is not float32");
    const float* data = out[0].GetTensorData<float>();
    return {info.GetShape(), {data, data + info.GetElementCount()}};
  }

 private:
  static Ort::Session open(const std::string& path) {
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    // Without a limit one tag job takes every core, and pages and videos wait.
    options.SetIntraOpNumThreads(app().limits.onnxIntraOpThreads);
    options.SetInterOpNumThreads(app().limits.onnxInterOpThreads);
    return Ort::Session(ortEnv(), P(path).c_str(), options);
  }

  Ort::Session session_;
  std::string input_, output_;
};

}  // namespace

ModelPtr loadOnnx(const std::string& path) { return std::make_shared<OnnxModel>(path); }

ModelSession::ModelSession(std::function<std::string()> path, ModelSessionOptions options)
    : path_(std::move(path)), options_(std::move(options)) {}
ModelSession::~ModelSession() {
  Locked lock;
  release();
}

ModelPtr ModelSession::get() {
  if (const auto loading = current_) {
    loading->ready.wait([&] { return loading->done; });
    if (loading->error) std::rethrow_exception(loading->error);
    return loading->model;
  }
  const auto mine = current_ = std::make_shared<Loading>();
  const std::string path = path_();
  {
    Unlocked others;
    try {
      mine->model = options_.load(path);
    } catch (...) {
      mine->error = std::current_exception();
    }
  }
  mine->done = true;
  mine->ready.notifyAll();
  if (!mine->error) return mine->model;
  // The next call tries again, rather than getting this error for good.
  if (current_ == mine) current_ = nullptr;
  std::rethrow_exception(mine->error);
}

void ModelSession::release() {
  clearTimer(idle_);
  idle_ = 0;
  if (!current_) return;
  // Taking a model apart and giving hundreds of MB back takes a while. A call still using it keeps it.
  background("release model", [old = std::move(current_)]() mutable {
    Unlocked others;
    old.reset();
    trimHeap();
  });
  current_ = nullptr;
}

void ModelSession::releaseLater() {
  clearTimer(idle_);
  idle_ = setTimer(options_.idleMs, [this] {
    idle_ = 0;
    if (!inFlight_) release();
  });
}

}  // namespace sakuya
