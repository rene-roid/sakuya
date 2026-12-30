#pragma once
#include <algorithm>
#include <any>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/db.hpp"

namespace sakuya {

/**
 * Which media match a filter, kept in memory between requests. Finding the matches is the slow part of a
 * tag or text search, and every page of a scroll, its total and the next filter on top of it need the same
 * ones. Counters written by triggers say when a set is out of date, so no code that writes has to remember
 * to clear anything.
 */

/** What changed. A bit each, to combine with |. */
enum Change : unsigned {
  /** Media added or removed. */
  CHANGED_IDS = 1,
  /** Library, type or like. */
  CHANGED_ATTRS = 2,
  /** Path or file name. */
  CHANGED_NAMES = 4,
  /** A tag put on or taken off an item. */
  CHANGED_LINKS = 8,
  /** Board contents. */
  CHANGED_BOARDS = 16,
};
using Changes = unsigned;

/** Creates the counters. Once, after opening the database. */
void initChangeTracking();
/** A value that differs whenever anything in `kinds` has changed since it was last read. */
std::string changeStamp(Changes kinds);

/** A set of media ids: a list for going through, bits for looking up. */
class IdSet {
 public:
  IdSet() = default;
  /** `ids` must be distinct. */
  explicit IdSet(std::vector<std::int32_t> ids) : ids_(std::move(ids)) {}
  const std::vector<std::int32_t>& ids() const { return ids_; }
  std::size_t size() const { return ids_.size(); }
  bool has(i64 id) const {
    if (bits_.empty()) buildBits();
    const auto word = static_cast<std::size_t>(id) >> 6;
    return word < bits_.size() && (bits_[word] >> (id & 63) & 1);
  }

 private:
  void buildBits() const;
  std::vector<std::int32_t> ids_;
  mutable std::vector<std::uint64_t> bits_;
};
using IdSetPtr = std::shared_ptr<const IdSet>;

/** Untyped part of `cachedUntil`. */
std::any cachedAny(const std::string& key, Changes kinds, const std::function<std::any()>& compute);

/** `compute()`, reused until something in `kinds` changes. The 400 last used are kept. */
template <class T>
T cachedUntil(const std::string& key, Changes kinds, const std::function<T()>& compute) {
  return std::any_cast<T>(cachedAny(key, kinds, [&] { return std::any(compute()); }));
}

/** A query for distinct media ids, as `id`. */
struct IdQuery {
  std::string sql;
  Values params;
  /** What can change the answer. With CHANGED_IDS among them, it only ever holds media that exist. */
  Changes kinds;
  std::string key() const;
};

/** Runs it, not cached. */
IdSet selectIds(const std::string& sql, const Values& params);
IdSetPtr idSet(const IdQuery& query);
IdSetPtr allMedia();
/** Media in every one of `lookups` that also meet `conds`, conditions on `media m`. */
IdSetPtr matchingMedia(const std::vector<IdQuery>& lookups, const std::vector<std::string>& conds, const Values& params);

/** Every shuffleKey() is below this prime. */
constexpr std::uint64_t SHUFFLE_RANGE = 2147483647;
/**
 * A pseudo-random number that is stable per id and seed. Squared, because a plain multiply-and-add modulo a
 * prime only turns one fixed circle of items: every picture was always followed by the same one.
 */
class ShuffleKey {
 public:
  explicit ShuffleKey(i64 seed);
  std::uint32_t operator()(i64 id) const {
    const std::uint64_t k = (static_cast<std::uint64_t>(id) % SHUFFLE_RANGE * 1103515245ULL + offset_) % SHUFFLE_RANGE;
    return static_cast<std::uint32_t>(k * k % SHUFFLE_RANGE);
  }

 private:
  std::uint64_t offset_;
};

struct Ranked {
  i64 id;
  double key;
};
/** The first `limit` of `ids` in (key, id) order that come after `after`. */
template <class KeyOf>
std::vector<Ranked> topByKey(const std::vector<std::int32_t>& ids, KeyOf keyOf, bool ascending, std::size_t limit,
                             const std::optional<Ranked>& after = {}) {
  auto before = [ascending](const Ranked& a, const Ranked& b) {
    if (a.key != b.key) return ascending ? a.key < b.key : a.key > b.key;
    return ascending ? a.id < b.id : a.id > b.id;
  };
  // A heap with the worst kept item on top: most of a big set is turned away by one comparison.
  std::vector<Ranked> top;
  for (const auto id : ids) {
    const Ranked item{id, static_cast<double>(keyOf(id))};
    if (top.size() >= limit && (limit == 0 || !before(item, top.front()))) continue;
    if (after && !before(*after, item)) continue;
    if (top.size() >= limit) {
      std::pop_heap(top.begin(), top.end(), before);
      top.pop_back();
    }
    top.push_back(item);
    std::push_heap(top.begin(), top.end(), before);
  }
  std::sort_heap(top.begin(), top.end(), before);
  return top;
}

}  // namespace sakuya
