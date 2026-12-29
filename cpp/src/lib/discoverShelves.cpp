#include "lib/discoverShelves.hpp"

#include "app/database.hpp"
#include "app/settings.hpp"
#include "core/unicode.hpp"

namespace sakuya {
namespace {

constexpr i64 DAY = 86'400'000;
// Picked with the metrics of apps/server/scripts/discover-eval.ts.
/** Rediscover: liked at least this long ago... */
constexpr i64 REDISCOVER_LIKED_DAYS = 60;
/** ...and not opened for at least this long. */
constexpr i64 REDISCOVER_UNOPENED_DAYS = 30;
/** "Because you like" shelves, one per strongest taste tag. */
constexpr std::size_t TAG_SHELVES = 3;
/** A Discover visit within this long of the previous one continues the same visit. */
constexpr i64 VISIT_GAP_MS = 30 * 60'000;

i64 timeSetting(const char* key) {
  const double at = parseNumber(getSetting(key)).value_or(0);
  return at > 0 && at < 9e15 ? static_cast<i64>(at) : 0;
}

std::optional<ShelfDef> tagShelf(const std::string& name) {
  Cursor c = db().query("SELECT id, category, display_name FROM tags WHERE name = ?", name);
  if (!c.next()) return std::nullopt;
  return ShelfDef{.id = "like:" + name,
                  .title = "Because you like " + tagLabelText(name, c.s(1), c.os(2)),
                  .subtitle = "not opened yet",
                  .tag = name,
                  .from = ShelfDef::Tag,
                  .tagId = c.i(0),
                  .unseen = true};
}

std::optional<ShelfDef> newShelf() {
  const i64 since = timeSetting("discover_last_visit");
  if (!since) return std::nullopt;
  return ShelfDef{.id = "new",
                  .title = "New since your last visit",
                  .subtitle = "added since you last opened Discover",
                  .where = "created_at > ?",
                  .params = {since}};
}

ShelfDef rediscoverShelf() {
  const i64 now = nowMs();
  return {.id = "rediscover",
          .title = "Rediscover",
          .subtitle = "liked a while ago, not opened since",
          // A like from before liked_at existed is old by definition.
          .where = "liked = 1 AND COALESCE(liked_at, 0) < ? AND COALESCE(last_viewed_at, 0) < ?",
          .params = {now - REDISCOVER_LIKED_DAYS * DAY, now - REDISCOVER_UNOPENED_DAYS * DAY}};
}

ShelfDef offBeatShelf() {
  return {.id = "offbeat",
          .title = "Off the beaten path",
          .subtitle = "close to your taste, not in it",
          .from = ShelfDef::Related,
          .unseen = true};
}

std::string spaced(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); i++)
    if (s[i] != '_') out += s[i];
    else if (!i || s[i - 1] != '_') out += ' ';
  return trim(out);
}

/** The first character of the text, or of every word, in capitals. */
std::string capitalised(std::string_view s, bool everyWord) {
  std::string out;
  bool start = true;
  eachChar(s, [&](char32_t, std::string_view bytes) {
    out += start ? toUpper(bytes) : std::string(bytes);
    start = everyWord && trim(bytes).empty();
  });
  return out;
}

}  // namespace

std::string tagLabelText(const std::string& name, const std::string& category, const std::optional<std::string>& displayName) {
  if (const std::string custom = trim(displayName.value_or("")); !custom.empty()) return custom;
  // Emoticon tags like ^_^ live among the short ones.
  if (jsLength(name) <= 3) return name;
  // The "(sao)" of "asuna_(sao)" is no part of the name, so it gets no capital.
  std::string base = name, qualifier;
  if (const auto open = name.rfind("_("); open != std::string::npos && open > 0 && name.back() == ')') {
    const std::string inside = name.substr(open + 2, name.size() - open - 3);
    if (!inside.empty() && inside.find_first_of("()") == std::string::npos) base = name.substr(0, open), qualifier = inside;
  }
  std::string label = spaced(base);
  if (category == "character" || category == "artist" || category == "copyright") label = capitalised(label, true);
  else if (category == "rating") label = capitalised(label, false);
  if (label.empty()) return name;
  qualifier = spaced(qualifier);
  return qualifier.empty() ? label : label + " (" + qualifier + ")";
}

std::vector<ShelfDef> shelfDefs(const std::vector<std::string>& tagNames) {
  std::vector<ShelfDef> out;
  for (std::size_t i = 0; i < std::min(TAG_SHELVES, tagNames.size()); i++)
    if (auto shelf = tagShelf(tagNames[i])) out.push_back(std::move(*shelf));
  if (auto shelf = newShelf()) out.push_back(std::move(*shelf));
  out.push_back(rediscoverShelf());
  out.push_back(offBeatShelf());
  return out;
}

std::optional<ShelfDef> shelfById(const std::string& id) {
  if (startsWith(id, "like:")) return tagShelf(id.substr(5));
  if (id == "new") return newShelf();
  if (id == "rediscover") return rediscoverShelf();
  if (id == "offbeat") return offBeatShelf();
  return std::nullopt;
}

void recordVisit() {
  const i64 now = nowMs(), at = timeSetting("discover_visit_at");
  if (at && now - at > VISIT_GAP_MS) setSetting("discover_last_visit", std::to_string(at));
  setSetting("discover_visit_at", std::to_string(now));
}

}  // namespace sakuya
