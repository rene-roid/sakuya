#include "services/characterClusters.hpp"

#include <cmath>
#include <numeric>
#include <unordered_map>

#include "core/vectors.hpp"

namespace sakuya {
namespace {

/** Disjoint sets of nodes, each knowing its character and the sum of its members' vectors. */
class Groups {
 public:
  Groups(const std::vector<ClusterNode>& nodes, std::size_t dims, const ClusterParams& params)
      : dims_(dims), params_(params), parent_(nodes.size()), size_(nodes.size(), 1), own_(nodes.size()) {
    std::iota(parent_.begin(), parent_.end(), 0);
    for (const auto& node : nodes) {
      character.push_back(node.characterId);
      sum_.push_back(node.vec);
    }
  }

  std::size_t find(std::size_t i) {
    while (parent_[i] != i) i = parent_[i] = parent_[parent_[i]];
    return i;
  }

  void join(std::size_t a, std::size_t b, bool checkMeans) {
    a = find(a);
    b = find(b);
    if (a == b || (character[a] && character[b] && character[a] != character[b])) return;
    if (checkMeans && params_.diff(dot(sum_[a], sum_[b], dims_) / (length(a) * length(b))) > params_.mergeLimit) return;
    if (size_[a] < size_[b]) std::swap(a, b);
    // Until a group grows, its sum is its one member's vector.
    if (own_[a].empty()) {
      own_[a].assign(sum_[a], sum_[a] + dims_);
      sum_[a] = own_[a].data();
    }
    for (std::size_t k = 0; k < dims_; k++) own_[a][k] += sum_[b][k];
    own_[b] = {};
    parent_[b] = a;
    size_[a] += size_[b];
    if (!character[a]) character[a] = character[b];
  }

  /** Of the group a root stands for. */
  std::vector<std::optional<i64>> character;

 private:
  double length(std::size_t i) const { return std::sqrt(double(dot(sum_[i], sum_[i], dims_))); }

  std::size_t dims_;
  const ClusterParams& params_;
  std::vector<std::size_t> parent_, size_;
  std::vector<const float*> sum_;
  std::vector<std::vector<float>> own_;
};

struct Edge {
  std::size_t a, b;
  double difference;
};

}  // namespace

ClusterResult clusterIncrementally(const std::vector<ClusterNode>& nodes, std::size_t dims, const std::unordered_set<i64>& newIds,
                                   const ClusterParams& params) {
  Groups groups(nodes, dims, params);
  std::unordered_map<i64, std::size_t> firstOfCharacter;
  std::vector<char> isNew;
  for (std::size_t i = 0; i < nodes.size(); i++) {
    isNew.push_back(!nodes[i].characterId && newIds.contains(nodes[i].id));
    if (!nodes[i].characterId) continue;
    const auto [first, added] = firstOfCharacter.emplace(*nodes[i].characterId, i);
    if (!added) groups.join(first->second, i, false);
  }

  const double reach = std::max(params.eps, params.assignThreshold);
  std::vector<Edge> edges;
  for (std::size_t i = 0; i < nodes.size(); i++) {
    if (!isNew[i]) continue;
    for (std::size_t j = 0; j < nodes.size(); j++) {
      // A pair of new detections is looked at once, from its lower index.
      if (j == i || (isNew[j] && j < i)) continue;
      const double d = params.diff(dot(nodes[i].vec, nodes[j].vec, dims));
      if (d <= reach && d <= (nodes[j].characterId ? params.assignThreshold : params.eps)) edges.push_back({i, j, d});
    }
  }
  std::stable_sort(edges.begin(), edges.end(), [](const Edge& x, const Edge& y) { return x.difference < y.difference; });
  for (const auto& e : edges) groups.join(e.a, e.b, params.mergeLimit < 1);

  ClusterResult out;
  std::unordered_map<std::size_t, std::size_t> groupOf;
  for (std::size_t i = 0; i < nodes.size(); i++) {
    if (nodes[i].characterId) continue;
    const std::size_t root = groups.find(i);
    if (const auto character = groups.character[root]) {
      out.assigned.emplace_back(nodes[i].id, *character);
      continue;
    }
    const auto [group, added] = groupOf.emplace(root, out.created.size());
    if (added) out.created.emplace_back();
    out.created[group->second].push_back(nodes[i].id);
  }
  std::erase_if(out.created, [&](const std::vector<i64>& group) {
    return group.size() < params.minSamples || std::none_of(group.begin(), group.end(), [&](i64 id) { return newIds.contains(id); });
  });
  return out;
}

}  // namespace sakuya
