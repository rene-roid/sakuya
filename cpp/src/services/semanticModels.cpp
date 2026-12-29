#include <algorithm>
#include <cmath>

#include "app/config.hpp"
#include "core/image.hpp"
#include "core/paths.hpp"
#include "core/vectors.hpp"
#include "services/clipTokenizer.hpp"
#include "services/download.hpp"
#include "services/modelSession.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

// CLIPImageProcessor for openai/clip-vit-base-patch32: the shorter side to 224 (bicubic), the middle cut out,
// normalized, one plane per colour.
constexpr int IMAGE_SIZE = 224;
constexpr double MEAN[3] = {0.48145466, 0.4578275, 0.40821073}, STD[3] = {0.26862954, 0.26130258, 0.27577711};

std::string modelPath(const char* file) { return joinPath(app().clipModelsDir, file); }

ModelSession& vision() {
  static ModelSession& session = *new ModelSession([] { return modelPath("vision.onnx"); });
  return session;
}
ModelSession& text() {
  static ModelSession& session = *new ModelSession([] { return modelPath("text.onnx"); });
  return session;
}
std::shared_ptr<const ClipTokenizer> tokenizer;
bool downloading = false;

Tensor clipPixels(const std::string& imagePath) {
  ImageOptions o;
  o.width = o.height = IMAGE_SIZE;
  o.fit = Fit::Cover;
  o.cubic = true;
  o.flatten = {255, 255, 255};
  const Pixels p = Image::open(imagePath, o).pixels();
  constexpr std::size_t COUNT = IMAGE_SIZE * IMAGE_SIZE;
  if (p.data.size() != COUNT * 3) throw ImageError("unexpected picture format");
  Tensor out{{1, 3, IMAGE_SIZE, IMAGE_SIZE}, std::vector<float>(COUNT * 3)};
  for (std::size_t c = 0; c < 3; c++)
    for (std::size_t i = 0; i < COUNT; i++) out.values[c * COUNT + i] = float((p.data[i * 3 + c] / 255.0 - MEAN[c]) / STD[c]);
  return out;
}

std::vector<float> embedImage(const std::string& imagePath) {
  return vision().use([&](Model& model) { return normalize(model.run(clipPixels(imagePath), "pixel_values", "image_embeds").values); });
}

std::vector<float> embedText(const std::string& query) {
  auto words = tokenizer;
  if (!words) {
    {
      Unlocked reading;
      words = std::make_shared<const ClipTokenizer>(ClipTokenizer::fromFiles(readFile(modelPath("vocab.json")), readFile(modelPath("merges.txt"))));
    }
    tokenizer = words;
  }
  Tensor in;
  in.ids = words->encode(query);
  in.shape = {1, i64(in.ids.size())};
  return text().use([&](Model& model) { return normalize(model.run(in, "input_ids", "text_embeds").values); });
}

}  // namespace

ClipEncoder& clipEncoder() {
  static ClipEncoder& encoder = *new ClipEncoder{embedImage, embedText};
  return encoder;
}

bool clipModelsDownloading() { return downloading; }
bool clipModelsReady() { return haveFiles(CLIP_MODEL_FILES, app().clipModelsDir); }
i64 clipModelBytes() { return sizeOfFiles(CLIP_MODEL_FILES, app().clipModelsDir); }
void releaseClipModels() {
  vision().release();
  text().release();
  tokenizer = nullptr;
}

Json enqueueClipModelDownload() {
  if (downloading) throw std::runtime_error("Search model download already in progress");
  const Json queued = enqueueJob("model-download", "Download search model", [](JobHandle& job) {
    Finally over([] { downloading = false; });
    downloadMissing(job, CLIP_MODEL_FILES, app().clipModelsDir, "Downloading the search model…");
    releaseClipModels();
    return std::string("Search model downloaded and ready.");
  });
  // It only starts once we let go of the lock.
  downloading = true;
  return queued;
}

}  // namespace sakuya
