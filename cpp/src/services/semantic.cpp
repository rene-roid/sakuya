#include <algorithm>
#include <cstring>
#include <list>

#include "app/config.hpp"
#include "app/database.hpp"
#include "core/paths.hpp"
#include "core/unicode.hpp"
#include "core/vectors.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

// --- Embedding -------------------------------------------------------------------------------------------

i64 embeddedCount() { return db().count("SELECT COUNT(*) FROM media_embeddings WHERE model = ?", CLIP_MODEL_ID); }
/** An embedding goes when its media does, so what is left over is what has none. */
i64 pendingCount() { return db().count("SELECT COUNT(*) FROM media") - embeddedCount(); }

void embedOne(i64 mediaId) {
  std::string image;
  const std::string thumb = thumbPathFor(mediaId);
  {
    auto c = db().query("SELECT path, type FROM media WHERE id = ?", mediaId);
    if (!c.next()) return;
    image = c.sv(1) == "video" ? thumb : c.s(0);
  }
  if (!exists(image)) throw std::runtime_error("no image to embed for media " + std::to_string(mediaId));
  std::vector<float> vec;
  try {
    vec = clipEncoder().image(image);
  } catch (const std::exception&) {
    // An original that can't be decoded; its thumbnail always can.
    if (image == thumb || !exists(thumb)) throw;
    vec = clipEncoder().image(thumb);
  }
  // Deleted while the model ran: the row would have nothing to belong to.
  if (db().getInt("SELECT 1 FROM media WHERE id = ?", mediaId)) saveEmbedding(mediaId, vec);
}

// --- The index in memory ---------------------------------------------------------------------------------

struct VectorIndex {
  std::string key;
  std::vector<std::int32_t> ids;
  /** `dims` float16 per id, one after the other. Kept half size: decoding costs less than the memory. */
  std::vector<std::uint16_t> halves;
  std::size_t dims = 0;
};
std::shared_ptr<const VectorIndex> vectorIndex;
TimerId indexTimer = 0;
/** Searches come in bursts while someone types; the index is dropped between them like a model. */
constexpr i64 INDEX_IDLE_MS = 5 * 60'000;

/** Changes whenever a row is added, replaced or deleted, along with its media too. */
std::string indexKey() {
  // One subquery each: MAX() next to another aggregate reads every row instead of the index's last.
  auto c = db().query("SELECT (SELECT MAX(media_id) FROM media_embeddings), (SELECT MAX(created_at) FROM media_embeddings WHERE model = ?)",
                      CLIP_MODEL_ID);
  c.next();
  return std::to_string(embeddedCount()) + ":" + std::to_string(c.i(0)) + ":" + std::to_string(c.i(1));
}

std::shared_ptr<const VectorIndex> loadIndex() {
  const std::string key = indexKey();
  if (!vectorIndex || vectorIndex->key != key) {
    vectorIndex = nullptr;  // before the new one, so that there are never two of them
    auto next = std::make_shared<VectorIndex>();
    next->key = key;
    const auto count = std::size_t(embeddedCount());
    next->ids.reserve(count);
    for (auto c = db().query("SELECT media_id, embedding FROM media_embeddings WHERE model = ? ORDER BY media_id", CLIP_MODEL_ID); c.next();) {
      const auto bytes = c.blob(1);
      if (next->ids.empty()) {
        next->dims = bytes.size() / 2;
        next->halves.resize(count * next->dims);
      }
      const std::size_t at = next->ids.size() * next->dims;
      // Little-endian on disk, as on every processor this runs on.
      std::memcpy(next->halves.data() + at, bytes.data(), std::min(bytes.size(), next->dims * 2));
      next->ids.push_back(std::int32_t(c.i(0)));
    }
    vectorIndex = std::move(next);
  }
  clearTimer(indexTimer);
  indexTimer = setTimer(INDEX_IDLE_MS, [] { vectorIndex = nullptr; });
  return vectorIndex;
}

/** Best first, and the newer of two that fit equally well: the order of every page and cursor. */
bool before(const Scored& a, const Scored& b) { return a.score != b.score ? a.score > b.score : a.id > b.id; }

// --- Text queries ----------------------------------------------------------------------------------------

/** The last few used, by key. */
template <class T>
class Recent {
 public:
  explicit Recent(std::size_t limit) : limit_(limit) {}
  /** Takes it out; `put` makes it the newest again. */
  std::optional<T> take(const std::string& key) {
    const auto it = std::find_if(items_.begin(), items_.end(), [&](const auto& item) { return item.first == key; });
    if (it == items_.end()) return std::nullopt;
    std::optional<T> found = std::move(it->second);
    items_.erase(it);
    return found;
  }
  void put(const std::string& key, T value) {
    take(key);
    items_.emplace_back(key, std::move(value));
    if (items_.size() > limit_) items_.pop_front();
  }
  void clear() { items_.clear(); }

 private:
  std::size_t limit_;
  std::list<std::pair<std::string, T>> items_;
};
Recent<std::vector<float>> embeddedTexts(64);
Recent<Scores> rankings(4);

/** Scrolling asks for the same description page after page; it is embedded once. */
std::vector<float> embedDescription(const std::string& key) {
  auto vec = embeddedTexts.take(key);
  if (!vec) vec = clipEncoder().text(key);
  embeddedTexts.put(key, *vec);
  return *vec;
}

}  // namespace

std::vector<i64> unembeddedMediaIds(std::optional<i64> libraryId) {
  const std::string pending = "SELECT id FROM media m WHERE NOT EXISTS (SELECT 1 FROM media_embeddings e WHERE e.media_id = m.id AND e.model = ?)";
  return libraryId ? db().ids(pending + " AND m.library_id = ? ORDER BY id", CLIP_MODEL_ID, *libraryId) : db().ids(pending + " ORDER BY id", CLIP_MODEL_ID);
}

Json semanticStatus() {
  const bool downloading = clipModelsDownloading(), ready = !downloading && clipModelsReady();
  return {{"status", downloading ? "downloading" : ready ? "ready" : "absent"},
          {"enabled", semanticSearchEnabled()},
          {"modelSizeBytes", ready ? Json(clipModelBytes()) : Json()},
          {"embeddedCount", embeddedCount()},
          {"pendingCount", pendingCount()}};
}

void saveEmbedding(i64 mediaId, const std::vector<float>& embedding) {
  db().run("INSERT INTO media_embeddings (media_id, model, embedding, created_at) VALUES (?, ?, ?, ?)"
           " ON CONFLICT (media_id) DO UPDATE SET model = excluded.model, embedding = excluded.embedding, created_at = excluded.created_at",
           mediaId, CLIP_MODEL_ID, packFloat16(embedding), nowMs());
}

std::string runEmbeddingJob(JobHandle& job, const std::vector<i64>& mediaIds) {
  if (!clipModelsReady()) throw std::runtime_error("The search model is not downloaded. Download it in Settings > AI Tagging first.");
  job.update({.total = i64(mediaIds.size()), .log = "Indexing " + std::to_string(mediaIds.size()) + " files for search by description…"});
  const int errors = eachWithProgress(
      job, mediaIds.size(),
      [](std::size_t done, std::size_t total) { return "Indexed " + std::to_string(done) + "/" + std::to_string(total) + " files…"; },
      [&](std::size_t i) { return "embedding failed for media " + std::to_string(mediaIds[i]) + ":"; },
      [&](std::size_t i) { embedOne(mediaIds[i]); });
  return "Completed. " + std::to_string(i64(mediaIds.size()) - errors) + " files indexed" +
         (errors ? ", " + std::to_string(errors) + " errors" : "") + ".";
}

Scores scoreAll(const std::vector<float>& query, const IdSet* allowed) {
  const auto index = loadIndex();
  const auto& ids = index->ids;
  const std::size_t dims = index->dims;
  if (dims && query.size() != dims)
    throw std::runtime_error("query has " + std::to_string(query.size()) + " dims, index " + std::to_string(dims));
  Scores out;
  const std::size_t most = allowed ? std::min(allowed->size(), ids.size()) : ids.size();
  out.ids.reserve(most);
  out.scores.reserve(most);
  const std::uint16_t* row = index->halves.data();
  for (std::size_t i = 0; i < ids.size(); i++, row += dims) {
    if (allowed && !allowed->has(ids[i])) continue;
    out.ids.push_back(ids[i]);
    const float score = dotHalf(row, query.data(), dims);
    // A damaged embedding can hold a NaN, which no order has a place for: it goes last.
    out.scores.push_back(score == score ? score : -1.0f);
  }
  return out;
}

std::vector<Scored> topAfter(const Scores& ranking, std::size_t limit, const std::optional<Scored>& after, const std::unordered_set<i64>* skip) {
  // A heap with the worst kept item on top: a page out of 100,000 costs one pass, and most are turned away
  // by one comparison.
  std::vector<Scored> top;
  if (!limit) return top;
  for (std::size_t i = 0; i < ranking.ids.size(); i++) {
    const Scored item{ranking.scores[i], ranking.ids[i]};
    if (top.size() == limit && !before(item, top.front())) continue;
    if (after && !before(*after, item)) continue;
    if (skip && skip->contains(item.id)) continue;
    if (top.size() == limit) {
      std::pop_heap(top.begin(), top.end(), before);
      top.pop_back();
    }
    top.push_back(item);
    std::push_heap(top.begin(), top.end(), before);
  }
  std::sort_heap(top.begin(), top.end(), before);
  return top;
}

std::vector<Scored> sortScores(const Scores& ranking) {
  std::vector<Scored> out;
  out.reserve(ranking.ids.size());
  for (std::size_t i = 0; i < ranking.ids.size(); i++) out.push_back({ranking.scores[i], ranking.ids[i]});
  std::sort(out.begin(), out.end(), before);
  return out;
}

std::optional<std::vector<float>> mediaEmbedding(i64 mediaId) {
  auto c = db().query("SELECT embedding FROM media_embeddings WHERE media_id = ? AND model = ?", mediaId, CLIP_MODEL_ID);
  return c.next() ? std::optional(unpackFloat16(c.blob(0))) : std::nullopt;
}

void clearDescriptionCache() {
  embeddedTexts.clear();
  rankings.clear();
}

DescribeResult describeSearch(const std::string& text, const std::string& key, const std::function<IdSetPtr()>& matches, bool fresh) {
  // The later pages of a search have no use for the counts.
  auto info = [&](const char* status) {
    return fresh ? Json{{"status", status}, {"embeddedCount", embeddedCount()}, {"pendingCount", pendingCount()}} : Json();
  };
  if (!semanticSearchEnabled()) return {info("disabled"), {}};
  if (!clipModelsReady()) return {info("no-model"), {}};
  std::string indexVersion;
  {
    const auto index = loadIndex();
    if (index->ids.empty()) return {info("empty"), {}};
    indexVersion = index->key;
  }
  // Later pages use the scores of the first. A first page never does: a like or a tag may have changed what
  // the filters match since.
  const std::string words = toLower(trim(text)), cacheKey = dump(Json::array({words, key, indexVersion}));
  auto ranking = rankings.take(cacheKey);
  if (fresh || !ranking) {
    const auto query = embedDescription(words);
    const IdSetPtr allowed = matches();
    ranking = scoreAll(query, allowed.get());
  }
  rankings.put(cacheKey, *ranking);
  return {info("ready"), std::move(*ranking)};
}

}  // namespace sakuya
