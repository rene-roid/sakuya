#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/util.hpp"

namespace sakuya {

/**
 * Variety for a ranked feed. Ranking scores each item on its own, so a batch of near-identical shots from
 * one folder all score alike and land as one block. This walks the ranked stream and, for each slot, takes
 * the best-ranked candidate that keeps the feed varied:
 *
 * - at most `folderCap` items from one folder in any `window` consecutive items,
 * - at most `reasonCap` items credited to the same reason tag in any `window` consecutive items,
 * - at most one of a group within dHash distance `dupDistance` in any `dupWindow` consecutive items.
 *
 * A candidate that breaks a rule is deferred, not dropped: it stays at the head of the queue and takes the
 * first slot where it fits. Only `lookahead` candidates are considered per slot. When none of them fits,
 * the rules are let go one at a time, least visible first: the reason cap, then the folder cap, then
 * near-duplicate spacing, since a fifth shot from one folder reads as variety gone thin while the same
 * picture twice reads as a bug. A library that is one folder still fills the feed, in rank order.
 *
 * The output depends only on the input order, never on page size, which is what lets the route serve pages
 * as slices of one stream.
 */
struct DiversifyOptions {
  int window;
  /** 0 turns the folder rule off. */
  int folderCap;
  /** 0 turns the reason rule off. */
  int reasonCap;
  /** Negative turns near-duplicate spacing off. */
  int dupDistance;
  int dupWindow;
  int lookahead;
};

struct Candidate {
  i64 id;
  /** From `Diversifier::folder`. */
  std::uint32_t folder;
  /** Any small number that stands for the reason tag; -1 for none. */
  std::int32_t reason = -1;
  std::optional<std::uint64_t> hash = {};
  /** Replaces the reason cap for this item, e.g. for a tag the user asked to see more of. */
  std::optional<int> reasonCap = {};
};

/** A stored dHash as a number; nothing when it isn't 16 hex digits. */
std::optional<std::uint64_t> hashBits(std::string_view hex);
/** Folder part of a media path, for either separator. */
std::string_view folderOf(std::string_view path);

class Diversifier {
 public:
  explicit Diversifier(const DiversifyOptions& options);
  /** The number of a folder: comparing those is what `next` does most. */
  std::uint32_t folder(std::string_view name);
  void push(const Candidate& item);
  /** Candidates waiting for a slot, deferred ones among them. */
  std::size_t pending() const { return queue_.size() - head_; }
  /** The next item of the varied feed; nothing when the queue is empty. */
  std::optional<i64> next();

 private:
  int rulesToDrop(const Candidate& c, int below) const;
  void count(const Candidate& c, int by);

  DiversifyOptions options_;
  std::size_t keep_;
  std::unordered_map<std::string, std::uint32_t> folders_;
  /** Waiting from `head_` on. */
  std::vector<Candidate> queue_;
  std::size_t head_ = 0;
  /** The last items given out, oldest first, and how many of the last `window - 1` share a folder or reason. */
  std::vector<Candidate> recent_;
  std::vector<int> byFolder_, byReason_;
};

/** The first `limit` of the varied order of everything pushed so far. */
std::vector<i64> takeVaried(Diversifier& from, std::size_t limit = SIZE_MAX);

/** One ranking to fuse, best first. */
struct RankedList {
  std::vector<i64> ids;
  double weight;
};
/** Weighted reciprocal-rank fusion, 1 / (k + rank) per list: no score scales to reconcile, only each list's order. */
std::vector<i64> fuseRankings(const std::vector<RankedList>& lists, std::size_t limit, double k);

}  // namespace sakuya
