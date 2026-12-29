#pragma once
#include <optional>
#include <string>
#include <vector>

#include "core/json.hpp"
#include "lib/idSets.hpp"

namespace sakuya {

struct MediaOrder {
  enum Sort { Recent, Name, Size, Random } sort = Recent;
  bool ascending = false;
  i64 seed = 1;
  /** Set when only this library's media can match: its own index is then the shorter walk. */
  std::optional<i64> libraryId;
};

/** Where a page stopped: the sort key and id of its last item. */
struct PageKey {
  i64 id;
  Value key;
};

/** The first `limit` media of `matches` (every one, or the library's, when null) in order, after `after`. */
std::vector<PageKey> inOrder(const IdSet* matches, const MediaOrder& order, std::size_t limit, std::optional<PageKey> after = {});

}  // namespace sakuya
