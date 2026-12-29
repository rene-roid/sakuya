#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/image.hpp"
#include "core/paths.hpp"
#include "lib/media.hpp"
#include "lib/phash.hpp"
#include "services/download.hpp"
#include "services/media_files.hpp"
#include "services/modelSession.hpp"
#include "services/models.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

constexpr int INPUT_SIZE = 448;
/** How many frames a video is tagged from. Measured in docs/video-tagging.md. */
constexpr int VIDEO_TAG_FRAMES = 5;
/** How often caches of tag links follow a tag job, which changes them every few seconds for hours. */
constexpr i64 TAG_JOB_REFRESH_MS = 30'000;

/** Around 800 MB once loaded. */
ModelSession& model() {
  static ModelSession& session = *new ModelSession([] { return app().modelPath; });
  return session;
}
bool downloading = false;
std::optional<std::vector<TaggerLabel>> loadedLabels;

const std::vector<TaggerLabel>& labels() {
  if (!loadedLabels) loadedLabels = parseLabels(readFile(app().modelTagsPath));
  return *loadedLabels;
}

std::string selectedModelId() { return getSetting("tagger_model"); }

/** Padded to a white square, 448 x 448, blue first, 0-255. */
Tensor preprocess(const std::string& imagePath) {
  ImageOptions o;
  o.width = o.height = INPUT_SIZE;
  o.fit = Fit::Contain;
  o.flatten = o.background = {255, 255, 255};
  const Pixels p = Image::open(imagePath, o).pixels();
  Tensor out{{1, INPUT_SIZE, INPUT_SIZE, 3}, std::vector<float>(INPUT_SIZE * INPUT_SIZE * 3)};
  if (p.data.size() != out.values.size()) throw ImageError("unexpected picture format");
  for (std::size_t i = 0; i < p.data.size(); i += 3)
    for (std::size_t c = 0; c < 3; c++) out.values[i + c] = p.data[i + 2 - c];
  return out;
}

/** The exported model normally ends in a sigmoid; this applies one when the output is raw logits. */
void toProbabilities(std::vector<float>& scores) {
  if (std::none_of(scores.begin(), scores.end(), [](double v) { return v < -0.0001 || v > 1.0001; })) return;
  for (float& v : scores) v = float(1 / (1 + std::exp(-double(v))));
}

std::vector<PredictedTag> predictTags(const std::string& imagePath) {
  auto scores = predictScores(imagePath);
  return selectTags(std::move(scores), labels(), confidenceThresholds());
}

/**
 * A video's tags from frames sampled across it, or nothing when none could be extracted. The model is the
 * expensive part (seconds per frame on a small processor), so it runs a fixed number of times whatever the
 * video's length, and only once per distinct-looking frame.
 */
std::optional<std::vector<PredictedTag>> predictVideoTags(const MediaRow& row) {
  const auto times = frameTimes(row.durationSeconds, VIDEO_TAG_FRAMES);
  if (times.empty() || !exists(row.path)) return std::nullopt;
  std::vector<std::vector<float>> scores;
  withVideoFrames(row.path, times, [&](const std::vector<std::string>& frames) {
    std::vector<FrameSignature> signatures(frames.size());
    std::vector<std::function<void()>> tasks;
    for (std::size_t i = 0; i < frames.size(); i++) tasks.push_back([&, i] { signatures[i] = frameSignature(frames[i]); });
    inParallel(tasks);
    for (const std::size_t i : distinctFrames(signatures)) scores.push_back(predictScores(frames[i]));
  });
  if (scores.empty()) return std::nullopt;
  return selectTags(combineFrameScores(std::move(scores)), labels(), confidenceThresholds());
}

void tagOneMedia(i64 mediaId) {
  const auto row = findMedia(mediaId);
  if (!row) throw std::runtime_error("media " + std::to_string(mediaId) + " not found");
  if (row->isVideo()) {
    if (!modelReady()) throw std::runtime_error("Tagger model not downloaded");
    if (const auto predicted = predictVideoTags(*row)) {
      applyPredictedTags(mediaId, *predicted);
      return;
    }
  }
  // Pictures are tagged from the original; a video ffmpeg can't sample falls back to its thumbnail.
  const std::string thumb = thumbPathFor(mediaId), image = row->isVideo() ? thumb : row->path;
  if (!exists(image)) throw std::runtime_error("no taggable image for media " + std::to_string(mediaId));
  std::vector<PredictedTag> predicted;
  try {
    predicted = predictTags(image);
  } catch (const std::exception&) {
    // An original that can't be decoded; its thumbnail always can.
    if (image == thumb || !exists(thumb)) throw;
    predicted = predictTags(thumb);
  }
  applyPredictedTags(mediaId, predicted);
}

}  // namespace

bool modelReady() { return exists(app().modelPath) && exists(app().modelTagsPath); }

std::vector<i64> untaggedMediaIds(std::optional<i64> libraryId) { return mediaIdsWhere("tagged_at IS NULL", libraryId); }
std::vector<i64> unhashedImageIds(std::optional<i64> libraryId) {
  return mediaIdsWhere("type = 'image' AND perceptual_hash IS NULL", libraryId);
}

Json taggerStatus() {
  const bool ready = !downloading && modelReady();
  const auto file = ready ? statFile(app().modelPath) : std::nullopt;
  return {{"status", downloading ? "downloading" : ready ? "ready" : "absent"},
          {"model", selectedModelId()},
          {"modelSizeBytes", file ? Json(file->size) : Json()},
          {"tagCount", ready ? Json(labels().size()) : Json()},
          {"untaggedCount", db().count("SELECT COUNT(*) FROM media WHERE tagged_at IS NULL")},
          {"unhashedCount", db().count("SELECT COUNT(*) FROM media WHERE type = 'image' AND perceptual_hash IS NULL")}};
}

void selectModel(const std::string& modelId) {
  if (downloading) throw std::runtime_error("Cannot switch models while a download is in progress");
  if (model().inFlight()) throw std::runtime_error("Cannot switch models while images are being tagged");
  if (std::none_of(TAGGER_MODELS.begin(), TAGGER_MODELS.end(), [&](const TaggerModel& m) { return modelId == m.id; }))
    throw std::runtime_error("Unknown model: " + modelId);
  if (selectedModelId() == modelId) return;
  setSetting("tagger_model", modelId);
  // Every model is kept under the same name, so what is there now belongs to the old one.
  model().release();
  loadedLabels.reset();
  removeAll(app().modelPath);
  removeAll(app().modelTagsPath);
}

std::vector<TaggerLabel> parseLabels(const std::string& csv) {
  std::vector<TaggerLabel> out;
  const auto lines = split(trim(csv), '\n');
  for (std::size_t i = 1; i < lines.size(); i++) {
    // No name in these lists has a comma in it.
    auto fields = split(lines[i], ',');
    fields.resize(3);
    const std::string category = trim(fields[2]);
    out.push_back({std::move(fields[1]), category == "9" ? "rating" : category == "4" ? "character" : "general"});
  }
  return out;
}

std::vector<float> predictScores(const std::string& imagePath) {
  if (!modelReady()) throw std::runtime_error("Tagger model not downloaded");
  auto scores = model().use([&](Model& m) { return m.run(preprocess(imagePath)).values; });
  toProbabilities(scores);
  return scores;
}

std::vector<PredictedTag> selectTags(std::vector<float> scores, const std::vector<TaggerLabel>& all, TagThresholds thresholds) {
  toProbabilities(scores);
  std::vector<PredictedTag> out;
  std::optional<std::size_t> rating;
  for (std::size_t i = 0; i < std::min(all.size(), scores.size()); i++) {
    const double confidence = scores[i];
    if (all[i].category == "rating") {
      if (!rating || confidence > scores[*rating]) rating = i;
    } else if (confidence >= (all[i].category == "character" ? thresholds.character : thresholds.general)) {
      out.push_back({all[i].name, all[i].category, confidence});
    }
  }
  if (rating) out.push_back({all[*rating].name, "rating", scores[*rating]});
  std::stable_sort(out.begin(), out.end(), [](const PredictedTag& a, const PredictedTag& b) { return a.confidence > b.confidence; });
  return out;
}

std::vector<float> combineFrameScores(std::vector<std::vector<float>> frames) {
  std::vector<float> out(frames.empty() ? 0 : frames[0].size());
  for (auto& frame : frames) {
    toProbabilities(frame);
    for (std::size_t i = 0; i < std::min(out.size(), frame.size()); i++) out[i] = std::max(out[i], frame[i]);
  }
  return out;
}

int applyPredictedTags(i64 mediaId, const std::vector<PredictedTag>& predicted) {
  const auto vetoes = db().ids("SELECT tag_id FROM media_tag_vetoes WHERE media_id = ?", mediaId);
  const std::unordered_set<i64> vetoed(vetoes.begin(), vetoes.end());
  int kept = 0;
  // One transaction for the swap, so that nobody ever sees the item without tags.
  rewritingLinks(mediaId, [&] {
    // Deleted while the model ran: nothing in the table refuses links to an item that is gone.
    if (!db().getInt("SELECT 1 FROM media WHERE id = ?", mediaId)) return;
    const auto old = db().ids("SELECT tag_id FROM media_tags WHERE media_id = ? AND source = 'ai'", mediaId);
    std::unordered_set<i64> touched(old.begin(), old.end());
    db().run("DELETE FROM media_tags WHERE media_id = ? AND source = 'ai'", mediaId);
    // The scores kept on sidecar and character links are written again below for what the AI still finds.
    db().run("UPDATE media_tags SET confidence = NULL WHERE media_id = ? AND source IN ('meta', 'character') AND confidence IS NOT NULL",
             mediaId);
    for (const auto& tag : predicted) {
      // Compared after following merges: a veto on a tag covers its old names too.
      const i64 tagId = upsertTag(tag.name, tag.category);
      if (vetoed.contains(tagId)) continue;
      kept++;
      touched.insert(tagId);
      linkTag(mediaId, tagId, TagSource::Ai, tag.confidence);
    }
    for (const i64 tagId : recomputeImplied({mediaId})) touched.insert(tagId);
    db().run("UPDATE media SET tagged_at = ? WHERE id = ?", nowMs(), mediaId);
    recountTags({touched.begin(), touched.end()});
  });
  // Each notice makes the next Discover page and tag list start from scratch. runTagJob sends the last one.
  if (nowMs() - linksChangedAt() >= TAG_JOB_REFRESH_MS) noteLinksChanged();
  return kept;
}

Json enqueueTagJob(const std::vector<i64>& mediaIds, const std::string& label, std::optional<i64> libraryId) {
  return enqueueJob("tag", label, [mediaIds](JobHandle& job) { return runTagJob(job, mediaIds); }, libraryId);
}

std::string runTagJob(JobHandle& job, const std::vector<i64>& mediaIds) {
  job.update({.total = i64(mediaIds.size()), .log = "Tagging " + std::to_string(mediaIds.size()) + " files…"});
  const int errors = eachWithProgress(
      job, mediaIds.size(),
      [](std::size_t done, std::size_t total) { return "Tagged " + std::to_string(done) + "/" + std::to_string(total) + " files…"; },
      [&](std::size_t i) { return "tagging failed for media " + std::to_string(mediaIds[i]) + ":"; },
      [&](std::size_t i) { tagOneMedia(mediaIds[i]); });
  noteLinksChanged();
  return "Completed. " + std::to_string(i64(mediaIds.size()) - errors) + " files tagged" +
         (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
}

std::string runHashJob(JobHandle& job, const std::vector<i64>& mediaIds) {
  job.update({.total = i64(mediaIds.size()), .log = "Hashing " + std::to_string(mediaIds.size()) + " images…"});
  int hashed = 0;
  const int errors = eachWithProgress(
      job, mediaIds.size(),
      [](std::size_t done, std::size_t total) { return "Hashed " + std::to_string(done) + "/" + std::to_string(total) + " images…"; },
      [&](std::size_t i) { return "hashing failed for media " + std::to_string(mediaIds[i]) + ":"; },
      [&](std::size_t i) {
        const auto row = findMedia(mediaIds[i]);
        if (!row || row->type != "image" || !exists(row->path)) return;
        const std::string hash = imageHash(row->path, row->id);
        db().run("UPDATE media SET perceptual_hash = ?, " PHASH_BANDS_SET " WHERE id = ?", hash, phashBands(hash), row->id);
        hashed++;
      },
      fileWorkers());
  return "Completed. " + std::to_string(hashed) + " hashed" + (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
}

Json enqueueModelDownload() {
  if (downloading) throw std::runtime_error("Model download already in progress");
  const std::string modelId = selectedModelId(), base = modelRepoBase(modelId);
  const Json queued = enqueueJob("model-download", "Download tagger model (" + modelId + ")", [base](JobHandle& job) {
    Finally over([] { downloading = false; });
    job.update({.total = 100, .log = "Downloading selected_tags.csv…"});
    downloadFile(base + "/selected_tags.csv", app().modelTagsPath, [](i64, i64) {});
    job.update({.progress = 2, .log = "Downloading model.onnx (~430 MB)…"});
    i64 lastPct = 0;
    downloadFile(base + "/model.onnx", app().modelPath, [&](i64 received, i64 total) {
      if (!total) return;
      const i64 pct = 2 + std::llround(double(received) / double(total) * 97);
      if (pct == lastPct) return;
      lastPct = pct;
      Locked lock;
      job.update({.progress = pct, .log = "Downloading model.onnx: " + megabytes(received) + " / " + megabytes(total) + " MB"});
    });
    loadedLabels.reset();
    model().release();
    return std::string("Model downloaded and ready.");
  });
  // It only starts once we let go of the lock.
  downloading = true;
  return queued;
}

void releaseModels() {
  model().release();
  releaseCharacterModels();
  releaseClipModels();
}

}  // namespace sakuya
