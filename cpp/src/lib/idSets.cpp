#include "lib/idSets.hpp"

#include <array>
#include <list>
#include <unordered_map>

#include "app/database.hpp"

namespace sakuya {
namespace {

constexpr const char* NAMES[] = {"ids", "attrs", "names", "links", "boards"};
constexpr int KINDS = 5;
constexpr std::pair<int, const char*> TRIGGERS[] = {
    {0, "INSERT ON main.media"},
    {0, "DELETE ON main.media"},
    {1, "UPDATE OF library_id, type, liked ON main.media"},
    {2, "UPDATE OF path, filename ON main.media"},
    {3, "INSERT ON main.media_tags"},
    {3, "DELETE ON main.media_tags"},
    {4, "INSERT ON main.board_media"},
    {4, "DELETE ON main.board_media"},
};

struct Entry {
  std::string key;
  std::string stamp;
  std::any value;
};
/** A Discover profile alone reads up to 240 tags. */
constexpr std::size_t CACHE_SIZE = 400;
// Most recently used first.
std::list<Entry> entries;
std::unordered_map<std::string_view, std::list<Entry>::iterator> byKey;

/** Below this many candidates, checking them one by one beats reading a whole library's ids. */
constexpr std::size_t FEW = 1000;

std::string paramsKey(const Values& params) {
  std::string out;
  for (const auto& p : params) {
    if (const auto* text = std::get_if<std::string>(&p)) out += std::to_string(text->size()) + ':' + *text;
    else if (const auto* n = std::get_if<i64>(&p)) out += std::to_string(*n);
    else if (const auto* d = std::get_if<double>(&p)) out += numberText(*d);
    out += '|';
  }
  return out;
}

}  // namespace

// TEMP, like the table they write: only this connection writes the database.
void initChangeTracking() {
  std::string sql = "CREATE TEMP TABLE changes_seen (ids INTEGER, attrs INTEGER, names INTEGER, links INTEGER, boards INTEGER);"
                    "INSERT INTO changes_seen VALUES (0, 0, 0, 0, 0);";
  int n = 0;
  for (const auto& [kind, on] : TRIGGERS)
    sql += "CREATE TEMP TRIGGER changes_seen_" + std::to_string(n++) + " AFTER " + on + " BEGIN UPDATE changes_seen SET " + NAMES[kind] +
           " = " + NAMES[kind] + " + 1; END;";
  db().exec(sql);
}

std::string changeStamp(Changes kinds) {
  Cursor c = db().query("SELECT ids, attrs, names, links, boards FROM changes_seen");
  c.next();
  std::string out;
  for (int k = 0; k < KINDS; k++)
    if (kinds >> k & 1) out += std::to_string(c.i(k)) + '.';
  return out;
}

void IdSet::buildBits() const {
  std::int32_t max = 0;
  for (const auto id : ids_) max = std::max(max, id);
  bits_.assign((static_cast<std::size_t>(max) >> 6) + 1, 0);
  for (const auto id : ids_) bits_[static_cast<std::size_t>(id) >> 6] |= 1ULL << (id & 63);
}

std::any cachedAny(const std::string& key, Changes kinds, const std::function<std::any()>& compute) {
  std::string stamp = changeStamp(kinds);
  if (const auto it = byKey.find(key); it != byKey.end()) {
    entries.splice(entries.begin(), entries, it->second);
    if (entries.front().stamp == stamp) return entries.front().value;
    std::any value = compute();
    // `compute` may have used the cache itself, moving or dropping this entry.
    if (const auto again = byKey.find(key); again != byKey.end()) {
      again->second->stamp = std::move(stamp);
      again->second->value = value;
      return value;
    }
    entries.push_front({key, std::move(stamp), value});
  } else {
    std::any value = compute();
    entries.push_front({key, std::move(stamp), std::move(value)});
  }
  byKey[entries.front().key] = entries.begin();
  std::any value = entries.front().value;
  if (entries.size() > CACHE_SIZE) {
    byKey.erase(entries.back().key);
    entries.pop_back();
  }
  return value;
}

std::string IdQuery::key() const { return sql + '\n' + paramsKey(params); }

IdSet selectIds(const std::string& sql, const Values& params) {
  std::vector<std::int32_t> ids;
  for (Cursor c = db().query(sql, params); c.next();) ids.push_back(static_cast<std::int32_t>(c.i(0)));
  return IdSet(std::move(ids));
}

IdSetPtr idSet(const IdQuery& query) {
  return cachedUntil<IdSetPtr>(query.key(), query.kinds, [&] { return std::make_shared<const IdSet>(selectIds(query.sql, query.params)); });
}

IdSetPtr allMedia() { return idSet({"SELECT id FROM media", {}, CHANGED_IDS}); }

IdSetPtr matchingMedia(const std::vector<IdQuery>& lookups, const std::vector<std::string>& conds, const Values& params) {
  const std::string where = join(conds, " AND ");
  auto plain = [&] {
    return conds.empty() ? allMedia() : idSet({"SELECT m.id FROM media m WHERE " + where, params, CHANGED_IDS | CHANGED_ATTRS});
  };
  if (lookups.empty()) return plain();

  std::string key = "match\n";
  Changes kinds = CHANGED_IDS | CHANGED_ATTRS;
  bool exist = false;
  for (const auto& l : lookups) {
    key += l.key() + '\n';
    kinds |= l.kinds;
    exist |= (l.kinds & CHANGED_IDS) != 0;
  }
  key += '\n' + where + '\n' + paramsKey(params);
  return cachedUntil<IdSetPtr>(key, kinds, [&]() -> IdSetPtr {
    std::vector<IdSetPtr> sets;
    for (const auto& l : lookups) sets.push_back(idSet(l));
    std::stable_sort(sets.begin(), sets.end(), [](const auto& a, const auto& b) { return a->size() < b->size(); });
    IdSetPtr found = sets[0];
    auto keep = [](const IdSet& from, auto test) {
      std::vector<std::int32_t> out;
      for (const auto id : from.ids())
        if (test(id)) out.push_back(id);
      return std::make_shared<const IdSet>(std::move(out));
    };
    if (sets.size() > 1)
      found = keep(*found, [&](std::int32_t id) { return std::all_of(sets.begin() + 1, sets.end(), [&](const auto& s) { return s->has(id); }); });
    if (!conds.empty() && found->size() <= FEW) {
      Values bound{"[" + joinIds(found->ids()) + "]"};
      bound.insert(bound.end(), params.begin(), params.end());
      return std::make_shared<const IdSet>(
          selectIds("SELECT m.id FROM media m WHERE m.id IN (SELECT value FROM json_each(?)) AND " + where, bound));
    }
    // Nothing stops a tag link from outliving its media row.
    if (conds.empty() && exist) return found;
    const IdSetPtr allowed = plain();
    return keep(*found, [&](std::int32_t id) { return allowed->has(id); });
  });
}

ShuffleKey::ShuffleKey(i64 seed) {
  const i64 s = seed % static_cast<i64>(SHUFFLE_RANGE);
  offset_ = static_cast<std::uint64_t>(s < 0 ? s + static_cast<i64>(SHUFFLE_RANGE) : s);
}

}  // namespace sakuya
