#include "lib/mediaOrder.hpp"

#include <cmath>

#include "app/database.hpp"

namespace sakuya {
namespace {

struct SortColumn {
  const char* key;
  const char* index;
};
constexpr SortColumn SORTS[] = {{"m.created_at", "created"}, {"lower(m.filename)", "name"}, {"m.size_bytes", "size"}};

/** Up to this many matches are cheaper to look up and sort than to find by walking an index. */
constexpr std::size_t FEW = 1500;

std::vector<PageKey> selectKeys(const MediaOrder& order, std::size_t limit, const std::optional<PageKey>& after, const IdSet* among) {
  const auto& [key, index] = SORTS[order.sort];
  std::vector<std::string> conds;
  Values params;
  if (among) {
    conds.push_back("m.id IN (SELECT value FROM json_each(?))");
    params.push_back("[" + joinIds(among->ids()) + "]");
  } else if (order.libraryId) {
    conds.push_back("m.library_id = ?");
    params.push_back(*order.libraryId);
  }
  if (after) {
    conds.push_back("(" + std::string(key) + ", m.id) " + (order.ascending ? ">" : "<") + " (?, ?)");
    params.push_back(after->key);
    params.push_back(after->id);
  }
  params.push_back(static_cast<i64>(limit));
  const std::string dir = order.ascending ? "asc" : "desc";
  // Named, because SQLite has no statistics here and picks a filter's index over the sort's.
  const std::string hint = among ? "" : std::string("INDEXED BY media_") + (order.libraryId ? "library_" : "") + index + "_idx";
  std::vector<PageKey> out;
  Cursor c = db().query("SELECT m.id, " + std::string(key) + " AS sort_key FROM media m " + hint +
                            (conds.empty() ? "" : " WHERE " + join(conds, " AND ")) + " ORDER BY sort_key " + dir + ", m.id " + dir + " LIMIT ?",
                        params);
  while (c.next()) out.push_back({c.i(0), order.sort == MediaOrder::Name ? Value(c.s(1)) : Value(c.i(1))});
  return out;
}

}  // namespace

std::vector<PageKey> inOrder(const IdSet* matches, const MediaOrder& order, std::size_t limit, std::optional<PageKey> after) {
  if (order.sort == MediaOrder::Random) {
    std::optional<Ranked> from;
    if (after) {
      const auto* whole = std::get_if<i64>(&after->key);
      const auto* real = std::get_if<double>(&after->key);
      from = Ranked{after->id, whole ? double(*whole) : real ? *real : 0};
    }
    std::vector<PageKey> out;
    for (const auto& r : topByKey(matches->ids(), ShuffleKey(order.seed), order.ascending, limit, from))
      out.push_back({r.id, static_cast<i64>(r.key)});
    return out;
  }
  if (!matches) return selectKeys(order, limit, after, nullptr);
  if (!matches->size()) return {};
  if (matches->size() <= FEW) return selectKeys(order, limit, after, matches);

  // A broad filter walks the sort's index and keeps what matches: a tag on half the library fills a page
  // of 60 from about 120 index entries, where sorting its matches read a row for each of them.
  const auto total = static_cast<double>(db().count("SELECT COUNT(*) FROM media"));
  // Half as much again as an even spread needs. Matches bunched up elsewhere cost further rounds.
  auto step = static_cast<std::size_t>(std::min(total, std::ceil(double(limit) * total / double(matches->size()) * 1.5) + 20));
  std::vector<PageKey> page;
  for (;;) {
    auto walked = selectKeys(order, step, after, nullptr);
    for (auto& row : walked) {
      if (!matches->has(row.id)) continue;
      page.push_back(row);
      if (page.size() == limit) return page;
    }
    if (walked.size() < step || walked.empty()) return page;
    after = walked.back();
    step = static_cast<std::size_t>(std::min(total, double(step) * 4));
  }
}

}  // namespace sakuya
