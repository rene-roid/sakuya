#include "lib/diversify.hpp"

#include <algorithm>
#include <bit>
#include <charconv>

namespace sakuya {

std::optional<std::uint64_t> hashBits(std::string_view hex) {
  std::uint64_t bits = 0;
  if (hex.size() != 16) return std::nullopt;
  const auto [end, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), bits, 16);
  if (ec != std::errc() || end != hex.data() + hex.size()) return std::nullopt;
  return bits;
}

std::string_view folderOf(std::string_view path) {
  const auto at = path.find_last_of("/\\");
  return at == std::string_view::npos ? std::string_view() : path.substr(0, at);
}

Diversifier::Diversifier(const DiversifyOptions& options)
    : options_(options), keep_(static_cast<std::size_t>(std::max({options.window, options.dupWindow, 1}) - 1)) {}

std::uint32_t Diversifier::folder(std::string_view name) {
  return folders_.try_emplace(std::string(name), static_cast<std::uint32_t>(folders_.size())).first->second;
}

void Diversifier::push(const Candidate& item) {
  if (head_ > 1024) {
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(head_));
    head_ = 0;
  }
  if (item.folder >= byFolder_.size()) byFolder_.resize(item.folder + 1);
  if (item.reason >= static_cast<std::int32_t>(byReason_.size())) byReason_.resize(static_cast<std::size_t>(item.reason) + 1);
  queue_.push_back(item);
}

/**
 * How many rules have to go before `c` fits: 0 none, 1 the reason cap, 2 the folder cap too, 3 all of them.
 * Anything from `below` up is as good as 3: the caller has a better candidate already.
 */
int Diversifier::rulesToDrop(const Candidate& c, int below) const {
  int level = 0;
  const int reasonCap = c.reasonCap.value_or(options_.reasonCap);
  if (options_.folderCap > 0 && byFolder_[c.folder] >= options_.folderCap) level = 2;
  else if (reasonCap > 0 && c.reason >= 0 && byReason_[static_cast<std::size_t>(c.reason)] >= reasonCap) level = 1;
  if (level >= below) return 3;
  if (options_.dupDistance >= 0 && c.hash) {
    const auto span = static_cast<std::size_t>(std::max(options_.dupWindow - 1, 0));
    for (std::size_t i = recent_.size() > span ? recent_.size() - span : 0; i < recent_.size(); i++)
      if (recent_[i].hash && std::popcount(*recent_[i].hash ^ *c.hash) <= options_.dupDistance) return 3;
  }
  return level;
}

void Diversifier::count(const Candidate& c, int by) {
  byFolder_[c.folder] += by;
  if (c.reason >= 0) byReason_[static_cast<std::size_t>(c.reason)] += by;
}

std::optional<i64> Diversifier::next() {
  if (!pending()) return std::nullopt;
  const std::size_t limit = std::min(queue_.size(), head_ + static_cast<std::size_t>(options_.lookahead));
  // The first that needs the fewest rules dropped, the head of the queue when nothing fits at all.
  std::size_t chosen = head_;
  int best = 3;
  for (std::size_t i = head_; i < limit && best; i++) {
    const int level = rulesToDrop(queue_[i], best);
    if (level < best) best = level, chosen = i;
  }
  const Candidate item = queue_[chosen];
  // Those passed over move up one, closing the gap: at most `lookahead` of them.
  std::move_backward(queue_.begin() + static_cast<std::ptrdiff_t>(head_), queue_.begin() + static_cast<std::ptrdiff_t>(chosen),
                     queue_.begin() + static_cast<std::ptrdiff_t>(chosen) + 1);
  head_++;

  recent_.push_back(item);
  if (options_.window > 1) {
    count(item, 1);
    const auto window = static_cast<std::size_t>(options_.window);
    if (recent_.size() >= window) count(recent_[recent_.size() - window], -1);
  }
  if (recent_.size() > keep_) recent_.erase(recent_.begin());
  return item.id;
}

std::vector<i64> takeVaried(Diversifier& from, std::size_t limit) {
  std::vector<i64> out;
  while (out.size() < limit) {
    const auto id = from.next();
    if (!id) break;
    out.push_back(*id);
  }
  return out;
}

std::vector<i64> fuseRankings(const std::vector<RankedList>& lists, std::size_t limit, double k) {
  std::unordered_map<i64, double> score;
  for (const auto& list : lists)
    for (std::size_t rank = 0; rank < list.ids.size(); rank++) score[list.ids[rank]] += list.weight / (k + double(rank) + 1);
  std::vector<std::pair<i64, double>> all(score.begin(), score.end());
  std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first > b.first; });
  std::vector<i64> out;
  for (std::size_t i = 0; i < std::min(limit, all.size()); i++) out.push_back(all[i].first);
  return out;
}

}  // namespace sakuya
