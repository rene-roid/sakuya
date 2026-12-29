#pragma once
// Interfaces of the services that run a model: the tagger, characters, search by description.
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "app/jobs.hpp"
#include "core/json.hpp"
#include "core/util.hpp"
#include "lib/idSets.hpp"

namespace sakuya {

// --- tagger.cpp ---------------------------------------------------------------------------------------
/** The tagger is downloaded. */
bool modelReady();
std::vector<i64> untaggedMediaIds(std::optional<i64> libraryId = {});
std::vector<i64> unhashedImageIds(std::optional<i64> libraryId = {});
Json enqueueTagJob(const std::vector<i64>& mediaIds, const std::string& label, std::optional<i64> libraryId = {});
std::string runTagJob(JobHandle& job, const std::vector<i64>& mediaIds);
std::string runHashJob(JobHandle& job, const std::vector<i64>& mediaIds);

// --- characters.cpp, characterModels.cpp --------------------------------------------------------------
std::vector<i64> unscannedMediaIds(std::optional<i64> libraryId = {});
bool characterModelsReady();
std::string runCharacterJob(JobHandle& job, const std::vector<i64>& mediaIds);
/** The folder of an item's cut-out faces. */
std::string characterCropDirFor(i64 mediaId);

// --- semantic.cpp, semanticModels.cpp -----------------------------------------------------------------
std::vector<i64> unembeddedMediaIds(std::optional<i64> libraryId = {});
bool clipModelsReady();
std::string runEmbeddingJob(JobHandle& job, const std::vector<i64>& mediaIds);

struct Scored {
  double score;
  i64 id;
};
/** Similarity of every item in the index (or those allowed) to one query, unsorted. */
struct Scores {
  std::vector<std::int32_t> ids;
  std::vector<float> scores;
};
/** The `limit` best that come after `after`, without those in `skip`. */
std::vector<Scored> topAfter(const Scores& ranking, std::size_t limit, const std::optional<Scored>& after = {},
                             const std::unordered_set<i64>* skip = nullptr);
/** All of them, best first. */
std::vector<Scored> sortScores(const Scores& ranking);
/** `allowed` null means everything. */
Scores scoreAll(const std::vector<float>& query, const IdSet* allowed = nullptr);
/** Null when the item has none. */
std::optional<std::vector<float>> mediaEmbedding(i64 mediaId);

struct DescribeResult {
  /** `{ status, embeddedCount, pendingCount }` */
  Json info;
  Scores ranking;
};
/**
 * Rank media by how well they fit a description. `key` names the filter and `matches` gives what it leaves
 * (null for everything), asked for only when the answer isn't cached. Lets go of the lock while the text is
 * embedded. `fresh`: the first page, which looks at the index again.
 */
DescribeResult describeSearch(const std::string& text, const std::string& key, const std::function<IdSetPtr()>& matches, bool fresh = true);

/** Free every loaded model at once, before the data folder moves. */
void releaseModels();

}  // namespace sakuya
