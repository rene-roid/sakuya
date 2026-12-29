#pragma once
#include <algorithm>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/util.hpp"

namespace sakuya {

struct ClusterNode {
  i64 id;
  /** Length 1, `dims` numbers. */
  const float* vec;
  std::optional<i64> characterId;
};

struct ClusterParams {
  /** CCIP difference under which two unassigned detections link (DBSCAN eps). */
  double eps;
  /** CCIP difference under which a detection joins a character through one of its members. */
  double assignThreshold;
  /**
   * CCIP difference allowed between the mean embeddings of two groups for them to join. Single linkage alone
   * chains: on Pepper&Carrot pages one link at a time walked from Carrot to other cats, then to houses and
   * birds. Checking the means stops a group drifting away from itself.
   */
  double mergeLimit;
  /** Smallest group of linked unassigned detections that becomes a new character. */
  std::size_t minSamples;
  double diffA, diffB;
  /** The CCIP difference that belongs to a cosine. */
  double diff(double cosine) const { return std::clamp(diffA - diffB * cosine, 0.0, 1.0); }
};

struct ClusterResult {
  /** A detection and the existing character it joins. */
  std::vector<std::pair<i64, i64>> assigned;
  /** Groups of detections that each form a new, unnamed character. */
  std::vector<std::vector<i64>> created;
};

/**
 * Incremental DBSCAN with min_samples 2, which is single linkage: two detections within `eps` belong
 * together, and so does everything linked to them. Only pairs with a new detection are compared, since every
 * older pair was already found too far apart on an earlier run. A link only joins two groups whose mean
 * embeddings are within `mergeLimit` too.
 *
 * Existing characters never merge here: a link that would join two is skipped, and because the closest are
 * taken first, a detection between two characters lands in the nearer one. Merging is a person's call.
 *
 * Touches nothing but its arguments: let go of the app lock first.
 */
ClusterResult clusterIncrementally(const std::vector<ClusterNode>& nodes, std::size_t dims, const std::unordered_set<i64>& newIds,
                                   const ClusterParams& params);

}  // namespace sakuya
