#pragma once
// Interfaces of the services that run a model: the tagger, characters, search by description.
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/jobs.hpp"
#include "app/settings.hpp"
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
/** `{ status, model, modelSizeBytes, tagCount, untaggedCount, unhashedCount }` */
Json taggerStatus();
/** Switch to another tagger. The files of the old one go, so the new one has to be downloaded. */
void selectModel(const std::string& modelId);
Json enqueueModelDownload();

struct TaggerLabel {
  std::string name;
  /** "rating", "character" or "general" */
  std::string category;
};
/** The model's selected_tags.csv: a header, then `tag_id,name,category,count` for each of its outputs. */
std::vector<TaggerLabel> parseLabels(const std::string& csv);
struct PredictedTag {
  std::string name, category;
  double confidence;
};
/** What the model makes of one picture, one number per label. Lets go of the lock. */
std::vector<float> predictScores(const std::string& imagePath);
/**
 * The tags a model output picks: every general and character tag scoring at least its category's threshold,
 * plus the single best rating whatever its score, highest first.
 */
std::vector<PredictedTag> selectTags(std::vector<float> scores, const std::vector<TaggerLabel>& labels, TagThresholds thresholds);
/** One score per label for a whole video: its highest in any of the frames. */
std::vector<float> combineFrameScores(std::vector<std::vector<float>> frames);
/** Replace an item's AI tags with `predicted`, minus any the user vetoed on it. How many were kept. */
int applyPredictedTags(i64 mediaId, const std::vector<PredictedTag>& predicted);

// --- characters.cpp, characterModels.cpp --------------------------------------------------------------
std::vector<i64> unscannedMediaIds(std::optional<i64> libraryId = {});
bool characterModelsReady();
std::string runCharacterJob(JobHandle& job, const std::vector<i64>& mediaIds);
/** The folder of an item's cut-out faces. */
std::string characterCropDirFor(i64 mediaId);

struct CcipParams {
  /** The detector's published confidence threshold (threshold.json). */
  double detectThreshold = 0.324;
  /** DBSCAN min_samples (cluster.json, dbscan_2). */
  int minSamples = 2;
  /** How the CCIP difference of two faces follows from their cosine: a - b * cosine, kept within 0 to 1. */
  double diffA = 0.5, diffB = 0.5;
};
/** The published values, `diffA` and `diffB` measured from the model's own metric. Lets go of the lock. */
CcipParams loadCcipParams();

/** A box in a picture, 0-1 of its size as shown. */
struct Box {
  double x, y, w, h;
};
struct DetectedCharacter {
  Box box;
  double score;
  /** The raw CCIP feature, 768 values. */
  std::vector<float> embedding;
};
/** Finds the characters in a picture file. Lets go of the lock. */
std::vector<DetectedCharacter> detectCharacters(const std::string& imagePath, const CcipParams& params);
bool characterModelsDownloading();
i64 characterModelBytes();
void releaseCharacterModels();
Json enqueueCharacterModelDownload();

/** `{ status, enabled, modelSizeBytes, pendingCount, detectionCount, characterCount }` */
Json characterStatus();
/**
 * Store what the detector found on one item and mark it scanned. One that is scanned already keeps its
 * detections, so a repeated run adds nothing. The new ids.
 */
std::vector<i64> saveDetections(i64 mediaId, const std::vector<DetectedCharacter>& found);
/** Decoded embeddings by detection, kept between the calls of one job so that only new ones are read. */
using DetectionVectors = std::unordered_map<i64, std::vector<float>>;
struct Clustered {
  std::size_t assigned = 0, created = 0;
};
/**
 * Place new detections: each joins the character one of its close neighbours belongs to, and linked groups of
 * unplaced ones become new unnamed characters. Lets go of the lock while it compares.
 */
Clustered clusterDetections(const std::vector<i64>& newIds, const CcipParams& params, DetectionVectors* vectors = nullptr);

/** `{ named, suggested, unnamed, unassignedCount, tagOnly }` */
Json listCharacters(bool includeHidden = false);
Json getCharacter(i64 id);
Json mediaDetections(i64 mediaId);
Json characterMedia(i64 id, i64 offset, i64 limit);
/** Every face of one character, best first. */
Json characterDetections(i64 id, i64 offset, i64 limit);
/**
 * Name a character: its media gain a character tag. A tag of that name is used, and a user tag becomes a
 * character tag; a general or rating tag is refused (naming the cat "carrot" must not turn the vegetable into
 * a character). A name another character has merges the two.
 */
Json nameCharacter(i64 id, const std::string& name);
Json acceptSuggestion(i64 id);
/** "Not X": the suggestion goes away and the character waits for a name. */
Json dismissSuggestion(i64 id);
/** Move every detection of `from` into `into` and delete `from`. Rejections stay rejected. */
Json mergeCharacters(i64 from, i64 into);
Json setCharacterHidden(i64 id, bool hidden);
Json setCharacterCover(i64 id, i64 detectionId);
/** "Not this character": the detection leaves its character for good, and a later run won't put it back. */
Json rejectDetection(i64 detectionId);
/** Put a detection in a character by hand. */
Json assignDetection(i64 detectionId, i64 characterId);
/**
 * Name one face. One in an unnamed group names the whole group; any other moves to the character with that
 * name, which is made for it when there is none.
 */
Json nameDetection(i64 detectionId, const std::string& name);
/** The cut-out of one detection, made when first asked for. Lets go of the lock. */
std::string detectionCropPath(i64 detectionId);

// --- semantic.cpp, semanticModels.cpp -----------------------------------------------------------------
std::vector<i64> unembeddedMediaIds(std::optional<i64> libraryId = {});
bool clipModelsReady();
std::string runEmbeddingJob(JobHandle& job, const std::vector<i64>& mediaIds);

/** What turns a picture or a description into a unit vector in the same space. Called holding the lock. */
struct ClipEncoder {
  std::function<std::vector<float>(const std::string& imagePath)> image;
  std::function<std::vector<float>(const std::string& query)> text;
};
/** CLIP, unless a test has put something else here. */
ClipEncoder& clipEncoder();
bool clipModelsDownloading();
i64 clipModelBytes();
void releaseClipModels();
Json enqueueClipModelDownload();

/** `{ status, enabled, modelSizeBytes, embeddedCount, pendingCount }` */
Json semanticStatus();
void saveEmbedding(i64 mediaId, const std::vector<float>& embedding);
/** Forget descriptions already looked for, as tests do. */
void clearDescriptionCache();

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

/** Free every loaded model at once, before the data folder moves. In tagger.cpp. */
void releaseModels();

}  // namespace sakuya
