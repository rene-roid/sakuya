#include <algorithm>
#include <cmath>

#include "app/config.hpp"
#include "core/image.hpp"
#include "core/paths.hpp"
#include "services/characterDetector.hpp"
#include "services/download.hpp"
#include "services/modelSession.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

// The preprocessing of dghs-imgutils (imgutils/generic/yolo.py, imgutils/metrics/ccip.py): the detector sees
// the whole picture stretched to 640 x 640, CCIP each cut-out stretched to 384 x 384, normalized as for CLIP.
constexpr int DETECT_SIZE = 640;
constexpr double DETECT_IOU = 0.5;
constexpr int CCIP_SIZE = 384;
constexpr double NO_MEAN[3] = {0, 0, 0}, NO_STD[3] = {1, 1, 1};
constexpr double CCIP_MEAN[3] = {0.48145466, 0.4578275, 0.40821073}, CCIP_STD[3] = {0.26862954, 0.26130258, 0.27577711};
/**
 * Comic pages run to 3500 px; more than this only costs time when the models see 640 and 384. It leaves
 * enough pixels for a character a sixth of the page tall.
 */
constexpr int MAX_DECODE = 2048;
/** A box smaller than this is a background figure CCIP can't identify. */
constexpr int MIN_BOX_PX = 24;
constexpr std::size_t MAX_DETECTIONS = 16, CCIP_BATCH = 4;

std::string modelPath(const char* file) { return joinPath(app().characterModelsDir, file); }

ModelSession& detector() {
  static ModelSession& session = *new ModelSession([] { return modelPath("detector.onnx"); });
  return session;
}
ModelSession& ccip() {
  static ModelSession& session = *new ModelSession([] { return modelPath("ccip_feat.onnx"); });
  return session;
}
bool downloading = false;

/** Row by row RGB bytes to one plane per colour, each (v / 255 - mean) / std. */
void toPlanes(const Pixels& p, const double (&mean)[3], const double (&std)[3], float* out) {
  const std::size_t count = std::size_t(p.width) * p.height;
  if (p.channels != 3) throw ImageError("unexpected picture format");
  for (int c = 0; c < 3; c++) {
    float values[256];
    for (int v = 0; v < 256; v++) values[v] = float((v / 255.0 - mean[c]) / std[c]);
    for (std::size_t i = 0; i < count; i++) *out++ = values[p.data[i * 3 + c]];
  }
}

/**
 * model_metrics.onnx scales each feature to length 1 and puts the cosine through a - b * cos and a clip. Two
 * probes give a and b, so that every pair can be compared by formula instead of a run of the model.
 */
void calibrate(CcipParams& params) {
  constexpr std::size_t DIMS = 768;
  // At cosines 1, 0.6 and -0.28 to the first.
  constexpr double PROBES[3][2] = {{1, 0}, {0.6, 0.8}, {-0.28, 0.96}};
  Tensor in{{3, i64(DIMS)}, std::vector<float>(3 * DIMS)};
  for (std::size_t i = 0; i < 3; i++)
    for (std::size_t k = 0; k < 2; k++) in.values[i * DIMS + k] = float(PROBES[i][k] * 3);
  const Tensor out = loadOnnx(modelPath("ccip_metrics.onnx"))->run(in, "input");
  const double d0 = out.values.at(0), d1 = out.values.at(1), d2 = out.values.at(2);
  params.diffA = d1 + (d1 - d0) * (0.6 / 0.4);
  params.diffB = (d1 - d0) / 0.4;
  if (std::abs(params.diffA - params.diffB * -0.28 - d2) > 1e-4) throw std::runtime_error("CCIP metric model is not the expected form");
}

/** The best of each heap of overlapping boxes: imgutils' _yolo_nms, which counts a box's last pixel as in it. */
std::vector<PixelBox> dropOverlaps(std::vector<PixelBox> boxes) {
  std::stable_sort(boxes.begin(), boxes.end(), [](const PixelBox& a, const PixelBox& b) { return a.score > b.score; });
  auto area = [](const PixelBox& b) { return (b.x1 - b.x0 + 1) * (b.y1 - b.y0 + 1); };
  std::vector<PixelBox> kept;
  for (const auto& b : boxes) {
    const bool covered = std::any_of(kept.begin(), kept.end(), [&](const PixelBox& k) {
      const double w = std::max(0.0, std::min(k.x1, b.x1) - std::max(k.x0, b.x0) + 1);
      const double h = std::max(0.0, std::min(k.y1, b.y1) - std::max(k.y0, b.y0) + 1);
      return w * h / (area(k) + area(b) - w * h) > DETECT_IOU;
    });
    if (!covered) kept.push_back(b);
  }
  return kept;
}

}  // namespace

std::vector<PixelBox> decodeYolo(const float* output, std::size_t rows, std::size_t anchors, double threshold, int width, int height) {
  std::vector<PixelBox> found;
  for (std::size_t j = 0; j < anchors; j++) {
    float score = 0;
    for (std::size_t r = 4; r < rows; r++) score = std::max(score, output[r * anchors + j]);
    if (score <= threshold) continue;
    const double cx = output[j], cy = output[anchors + j], w = output[2 * anchors + j], h = output[3 * anchors + j];
    found.push_back({cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2, score});
  }
  found = dropOverlaps(std::move(found));
  for (auto& b : found) {
    const double sx = double(width) / DETECT_SIZE, sy = double(height) / DETECT_SIZE;
    b.x0 = std::round(std::clamp(b.x0 * sx, 0.0, double(width)));
    b.y0 = std::round(std::clamp(b.y0 * sy, 0.0, double(height)));
    b.x1 = std::round(std::clamp(b.x1 * sx, 0.0, double(width)));
    b.y1 = std::round(std::clamp(b.y1 * sy, 0.0, double(height)));
  }
  return found;
}

CcipParams loadCcipParams() {
  Unlocked others;
  CcipParams params;
  params.minSamples = Json::parse(readFile(modelPath("ccip_cluster.json"))).at("dbscan_2").at("min_samples").get<int>();
  calibrate(params);
  params.detectThreshold = Json::parse(readFile(modelPath("detector_threshold.json"))).at("threshold").get<double>();
  return params;
}

std::vector<DetectedCharacter> detectCharacters(const std::string& imagePath, const CcipParams& params) {
  Pixels picture;
  Tensor square{{1, 3, DETECT_SIZE, DETECT_SIZE}, std::vector<float>(3 * DETECT_SIZE * DETECT_SIZE)};
  {
    Unlocked reading;
    ImageOptions o;
    o.width = o.height = MAX_DECODE;
    o.withoutEnlargement = true;
    o.flatten = {255, 255, 255};
    picture = Image::open(imagePath, o).pixels();
    ImageOptions stretch;
    stretch.width = stretch.height = DETECT_SIZE;
    stretch.fit = Fit::Fill;
    stretch.cubic = true;
    toPlanes(Image::fromPixels(picture, stretch).pixels(), NO_MEAN, NO_STD, square.values.data());
  }
  auto boxes = detector().use([&](Model& model) {
    const Tensor out = model.run(square);
    return decodeYolo(out.values.data(), std::size_t(out.shape.at(1)), std::size_t(out.shape.at(2)), params.detectThreshold, picture.width,
                      picture.height);
  });
  std::erase_if(boxes, [](const PixelBox& b) { return b.x1 - b.x0 < MIN_BOX_PX || b.y1 - b.y0 < MIN_BOX_PX; });
  if (boxes.size() > MAX_DETECTIONS) boxes.resize(MAX_DETECTIONS);

  std::vector<DetectedCharacter> found;
  for (const auto& batch : chunked(boxes, CCIP_BATCH)) {
    constexpr std::size_t EACH = 3 * CCIP_SIZE * CCIP_SIZE;
    const Tensor out = ccip().use([&](Model& model) {
      Tensor in{{i64(batch.size()), 3, CCIP_SIZE, CCIP_SIZE}, std::vector<float>(batch.size() * EACH)};
      for (std::size_t i = 0; i < batch.size(); i++) {
        const PixelBox& b = batch[i];
        ImageOptions o;
        o.crop = {int(b.x0), int(b.y0), int(b.x1 - b.x0), int(b.y1 - b.y0)};
        o.width = o.height = CCIP_SIZE;
        o.fit = Fit::Fill;
        o.linear = true;
        toPlanes(Image::fromPixels(picture, o).pixels(), CCIP_MEAN, CCIP_STD, &in.values[i * EACH]);
      }
      return model.run(in);
    });
    const std::size_t dims = out.values.size() / batch.size();
    const double width = picture.width, height = picture.height;
    for (std::size_t i = 0; i < batch.size(); i++) {
      const PixelBox& b = batch[i];
      const auto feature = out.values.begin() + std::ptrdiff_t(i * dims);
      found.push_back({{b.x0 / width, b.y0 / height, (b.x1 - b.x0) / width, (b.y1 - b.y0) / height},
                       b.score,
                       {feature, feature + std::ptrdiff_t(dims)}});
    }
  }
  return found;
}

bool characterModelsDownloading() { return downloading; }
bool characterModelsReady() { return haveFiles(CHARACTER_MODEL_FILES, app().characterModelsDir); }
i64 characterModelBytes() { return sizeOfFiles(CHARACTER_MODEL_FILES, app().characterModelsDir); }
void releaseCharacterModels() {
  detector().release();
  ccip().release();
}

Json enqueueCharacterModelDownload() {
  if (downloading) throw std::runtime_error("Character model download already in progress");
  const Json queued = enqueueJob("model-download", "Download character models", [](JobHandle& job) {
    Finally over([] { downloading = false; });
    downloadMissing(job, CHARACTER_MODEL_FILES, app().characterModelsDir, "Downloading character models…");
    releaseCharacterModels();
    return std::string("Character models downloaded and ready.");
  });
  // It only starts once we let go of the lock.
  downloading = true;
  return queued;
}

}  // namespace sakuya
