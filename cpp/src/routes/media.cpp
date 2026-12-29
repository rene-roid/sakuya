#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_set>

#include "app/database.hpp"
#include "app/enums.hpp"
#include "app/settings.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "core/unicode.hpp"
#include "core/validate.hpp"
#include "lib/idSets.hpp"
#include "lib/media.hpp"
#include "lib/mediaOrder.hpp"
#include "lib/phash.hpp"
#include "routes/routes.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

// --- What a list request asks for -------------------------------------------------------------------------

struct Filter {
  /** Conditions on the media row itself. */
  std::vector<std::string> conds;
  Values params;
  /** Matches found through another table: tags, search, a board. Each narrows the result further. */
  std::vector<IdQuery> lookups;
};

struct ListQuery {
  Filter filter;
  MediaOrder order;
  /** Search by description: ranks by likeness to the text instead of `order`. */
  std::string describe;
  /** An index in the order asked for holds exactly the matches. */
  bool indexed = false;
};

template <class Pred>
bool anyChar(std::string_view text, Pred pred) {
  bool found = false;
  eachChar(text, [&](char32_t c, std::string_view) { found = found || pred(c); });
  return found;
}

/** The words of a search term. "Quoted words" count as one, without the quotes. */
std::vector<std::string> wordsOf(std::string_view term) {
  std::vector<std::string> words;
  std::string word;
  std::size_t skipTo = 0, at = 0;
  auto finish = [&] {
    if (!word.empty()) words.push_back(std::move(word));
    word.clear();
  };
  eachChar(term, [&](char32_t c, std::string_view bytes) {
    const std::size_t here = at;
    at += bytes.size();
    if (here < skipTo) return;
    if (c == '"' && word.empty()) {
      const auto close = term.find('"', here + 1);
      if (close != std::string_view::npos && close > here + 1) {
        words.emplace_back(term.substr(here + 1, close - here - 1));
        skipTo = close + 1;
        return;
      }
    }
    if (isSpace(c)) finish();
    else word += bytes;
  });
  finish();
  return words;
}

/**
 * The full-text query for a set of search terms. Each word is quoted, so nothing typed can be read as an
 * operator (a bare AND, * or : would be an error, and the search box a 500), and ends in * to match from
 * the beginning of a word. Words may come in any order, across the name and the tags; "quoted words" have
 * to sit next to each other. A term of nothing but punctuation matches nothing.
 *
 * From the beginning only: "aku" doesn't find "sakuya". That is the price of an index, and what people
 * expect of a search that answers while they type.
 */
std::string matchExpression(const std::vector<std::string>& terms) {
  auto quote = [](std::string_view text) { return "\"" + replaceAll(std::string(text), "\"", "\"\"") + "\""; };
  std::vector<std::string> all;
  for (const auto& term : terms) {
    std::vector<std::string> words;
    for (const auto& word : wordsOf(term))
      if (anyChar(word, isLetterOrDigit)) words.push_back(quote(word) + "*");
    if (words.empty()) words.push_back(quote(term) + "*");
    const std::string expression = "(" + join(words, " AND ") + ")";
    const auto target = siblingTargetName(normalizeTagName(term));
    all.push_back(target ? "(" + expression + " OR " + quote(*target) + ")" : expression);
  }
  return join(all, " AND ");
}

IdQuery inIndex(const std::string& where, Values params) {
  return {"SELECT rowid AS id FROM media_fts WHERE " + where, std::move(params), CHANGED_IDS | CHANGED_NAMES | CHANGED_LINKS};
}

/** Tag names from a list, without empty ones and repeats. */
std::vector<std::string> tagList(const std::vector<std::string>& raw) {
  std::vector<std::string> out;
  for (const auto& item : raw)
    if (std::string name = normalizeTagName(item); !name.empty() && std::find(out.begin(), out.end(), name) == out.end())
      out.push_back(std::move(name));
  return out;
}

/**
 * Shared by the list and by /api/media/ids, so "select all matching" can never drift from what the grid
 * shows.
 */
ListQuery readList(const Request& req, const Input& in) {
  ListQuery q;
  auto& [conds, params, lookups] = q.filter;
  auto where = [&](const char* cond, Value value) {
    conds.push_back(cond);
    params.push_back(std::move(value));
  };
  q.order.libraryId = in.maybeInteger("libraryId");
  const auto board = in.maybeInteger("boardId");
  const auto type = in.maybeOneOf("type", SAKUYA_MEDIA_TYPES);
  const bool liked = in.maybeInteger("liked").value_or(0) != 0;
  q.describe = trim(in.maybeText("describe", 0, 500).value_or(""));
  const std::string sort = in.maybeOneOf("sort", {"recent", "name", "size", "random"}).value_or("recent");
  q.order.sort = sort == "name" ? MediaOrder::Name : sort == "size" ? MediaOrder::Size : sort == "random" ? MediaOrder::Random : MediaOrder::Recent;
  q.order.ascending = in.maybeOneOf("dir", {"asc", "desc"}).value_or(sort == "name" ? "asc" : "desc") == "asc";
  q.order.seed = in.maybeInteger("seed").value_or(1);

  if (q.order.libraryId) where("m.library_id = ?", *q.order.libraryId);
  if (type) where("m.type = ?", *type);
  if (liked) conds.push_back("m.liked = 1");
  if (board) lookups.push_back({"SELECT media_id AS id FROM board_media WHERE board_id = ?", {*board}, CHANGED_BOARDS | CHANGED_IDS});

  // Several ?q= narrow one search. They go into one full-text query, so the index is walked once.
  std::vector<std::string> spaced, unspaced;
  for (const auto& raw : req.queryAll("q")) {
    const std::string term = trim(raw);
    // Chinese and Japanese put no spaces between words, so the index holds a whole run of them as one word
    // and only finds its beginning. Those are looked for anywhere in the text instead.
    if (!term.empty()) (anyChar(term, isUnspacedScript) ? unspaced : spaced).push_back(term);
  }
  if (!spaced.empty()) lookups.push_back(inIndex("media_fts MATCH ?", {matchExpression(spaced)}));
  for (const auto& term : unspaced)
    for (const auto& word : wordsOf(term)) {
      std::string sql = "path LIKE ? ESCAPE '\\' OR tags LIKE ? ESCAPE '\\'";
      Values bound = {likeContains(word), likeContains(word)};
      if (const auto target = siblingTargetName(normalizeTagName(word))) {
        sql += " OR tags LIKE ?";
        bound.push_back("%" + *target + "%");
      }
      lookups.push_back(inIndex(sql, std::move(bound)));
    }

  // A merged tag's old name finds what it was merged into.
  for (const auto& name : canonicalTagNames(tagList(split(in.maybeText("tags").value_or(""), ','))))
    // By id: a tag created since would otherwise be a new answer to the same query.
    lookups.push_back({"SELECT media_id AS id FROM media_tags WHERE tag_id = ?", {findTag(name).value_or(-1)}, CHANGED_LINKS});

  q.indexed = lookups.empty() && q.order.sort != MediaOrder::Random && !type && !liked;
  return q;
}

IdSetPtr matchesOf(const Filter& f) { return matchingMedia(f.lookups, f.conds, f.params); }

i64 countMedia(const Filter& f) {
  const std::string sql = "SELECT COUNT(*) FROM media m" + (f.conds.empty() ? "" : " WHERE " + join(f.conds, " AND "));
  return cachedUntil<i64>(IdQuery{sql, f.params, CHANGED_IDS | CHANGED_ATTRS}.key(), CHANGED_IDS | CHANGED_ATTRS,
                          [&] { return db().count(sql, f.params); });
}

/** Ranks everything, or what the grid's other filters leave. */
DescribeResult describe(const ListQuery& q, bool fresh) {
  std::string key = IdQuery{join(q.filter.conds, " AND "), q.filter.params, 0}.key();
  for (const auto& lookup : q.filter.lookups) key += "\n" + lookup.key();
  return describeSearch(q.describe, key,
                        [&q]() -> IdSetPtr { return q.filter.conds.empty() && q.filter.lookups.empty() ? nullptr : matchesOf(q.filter); }, fresh);
}

Json cursorOf(const Value& key, i64 id) {
  return encodeCursor(Json::array({std::visit(
                                       [](const auto& v) -> Json {
                                         if constexpr (std::is_same_v<std::decay_t<decltype(v)>, Blob>) return nullptr;
                                         else return v;
                                       },
                                       key),
                                   id}));
}
PageKey readCursor(const std::string& cursor) {
  const Json parts = decodeCursor(cursor);
  if (parts.size() < 2 || !parts[1].is_number()) throw HttpError(400, "Invalid cursor");
  const Json& key = parts[0];
  Value value = nullptr;
  if (key.is_string()) value = key.get<std::string>();
  else if (key.is_number_float()) value = key.get<double>();
  else if (key.is_number()) value = key.get<i64>();
  return {parts[1].get<i64>(), std::move(value)};
}

void listMedia(Request& req, Response& res) {
  const Input in(req.queryObject(), true);
  const ListQuery q = readList(req, in);
  const auto limit = static_cast<std::size_t>(in.maybeInteger("limit", {1, 200}).value_or(60));
  const auto cursor = in.maybeText("cursor");
  std::optional<PageKey> after;
  if (cursor && !cursor->empty()) after = readCursor(*cursor);

  std::vector<i64> ids;
  Json next = nullptr, total = nullptr, semantic = nullptr;
  if (!q.describe.empty()) {
    std::optional<Scored> from;
    if (after) {
      const auto* real = std::get_if<double>(&after->key);
      const auto* whole = std::get_if<i64>(&after->key);
      if (!real && !whole) throw HttpError(400, "Invalid cursor");
      from = Scored{real ? *real : double(*whole), after->id};
    }
    auto result = describe(q, !after);
    const auto page = topAfter(result.ranking, limit, from);
    for (const auto& r : page) ids.push_back(r.id);
    if (page.size() == limit) next = cursorOf(page.back().score, page.back().id);
    if (!after) total = result.ranking.ids.size();
    semantic = std::move(result.info);
  } else {
    const IdSetPtr matches = q.indexed ? nullptr : matchesOf(q.filter);
    const auto page = inOrder(matches.get(), q.order, limit, after);
    for (const auto& r : page) ids.push_back(r.id);
    if (page.size() == limit) next = cursorOf(page.back().key, page.back().id);
    // It describes the filter, not the page, so the client keeps the one from page one.
    if (!after) total = matches ? static_cast<i64>(matches->size()) : countMedia(q.filter);
  }
  Json body = {{"items", written(mediaInOrder(ids))}, {"nextCursor", std::move(next)}, {"total", std::move(total)}};
  if (!semantic.is_null()) body["semantic"] = std::move(semantic);
  res.json(body);
}

void listIds(Request& req, Response& res) {
  const ListQuery q = readList(req, Input(req.queryObject(), true));
  std::vector<i64> ids;
  if (!q.describe.empty()) {
    for (const auto& r : sortScores(describe(q, true).ranking)) ids.push_back(r.id);
  } else {
    const IdSetPtr matches = q.indexed ? nullptr : matchesOf(q.filter);
    for (const auto& r : inOrder(matches.get(), q.order, 1u << 31)) ids.push_back(r.id);
  }
  // Tens of thousands of them, so written by hand.
  std::string text = "[";
  text.reserve(ids.size() * 8 + 2);
  for (const i64 id : ids) {
    if (text.size() > 1) text += ',';
    writeInteger(text, id);
  }
  text += ']';
  res.json({{"ids", written(text)}, {"total", ids.size()}});
}

void listDuplicates(Request&, Response& res) {
  struct Group {
    std::string hash;
    Json items = Json::array();
    i64 wasted = 0;
  };
  std::vector<Group> groups;
  i64 files = 0, wasted = 0;
  // Oldest first within each hash: the first is the original, the rest is what a cleanup would free.
  for (Cursor c = db().query("SELECT id, content_hash, size_bytes FROM media WHERE content_hash IN (SELECT content_hash FROM media"
                             " WHERE content_hash IS NOT NULL GROUP BY content_hash HAVING COUNT(*) > 1)"
                             " ORDER BY content_hash, created_at ASC");
       c.next();) {
    if (groups.empty() || groups.back().hash != c.sv(1)) groups.push_back({c.s(1)});
    else groups.back().wasted += c.i(2);
    groups.back().items.push_back(c.i(0));
    files++;
  }
  std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.wasted > b.wasted; });
  std::vector<i64> ids;
  for (const auto& g : groups)
    for (const auto& id : g.items) ids.push_back(id.get<i64>());
  const auto media = mediaInOrder(ids);
  Json out = Json::array();
  std::size_t at = 0;
  for (auto& g : groups) {
    for (auto& item : g.items) item = written(media[at++].text);
    wasted += g.wasted;
    out.push_back({{"contentHash", g.hash}, {"items", std::move(g.items)}, {"wastedBytes", g.wasted}});
  }
  const std::size_t count = out.size();
  res.json({{"groups", std::move(out)}, {"groupCount", count}, {"fileCount", files}, {"wastedBytes", wasted}});
}

// --- One item ---------------------------------------------------------------------------------------------

Json detailOf(i64 id) {
  Json media;
  {
    Cursor c = db().query(MEDIA_SELECT + "WHERE m.id = ?", id);
    if (!c.next()) throw HttpError(404, "Not found");
    media = mediaJson(c);
  }
  media["tags"] = db().rows(
      "SELECT t.name, t.category, t.display_name AS displayName, mt.confidence, mt.source"
      " FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = ?"
      " ORDER BY CASE t.category WHEN 'artist' THEN 0 WHEN 'copyright' THEN 1 WHEN 'rating' THEN 2 WHEN 'character' THEN 3 ELSE 4 END,"
      " mt.confidence DESC, t.name",
      id);
  media["boards"] = db().rows(
      "SELECT b.id, b.name, b.created_at AS createdAt FROM board_media bm JOIN boards b ON b.id = bm.board_id"
      " WHERE bm.media_id = ? ORDER BY b.name",
      id);
  media["sourceUrl"] = orNull(db().getText("SELECT source_url FROM media WHERE id = ?", id));
  return media;
}

void similarTo(Request& req, Response& res) {
  const MediaRow row = mediaOr404(req.id());
  MediaItems duplicates;
  if (row.contentHash) duplicates = mediaList("WHERE m.content_hash = ? AND m.id != ? LIMIT 24", *row.contentHash, row.id);

  std::vector<i64> near;
  if (row.perceptualHash) {
    // One lookup per band, answered from that band's index alone. UNION ALL and not a chain of ORs, which
    // SQLite planned through the index on the media type.
    static const std::string CANDIDATES = [] {
      std::string sql;
      for (int i = 0; i < PHASH_BANDS; i++)
        sql += std::string(i ? " UNION ALL " : "") + "SELECT id, perceptual_hash FROM media WHERE phash_b" + std::to_string(i) + " = ? AND type = 'image'";
      return sql;
    }();
    std::unordered_set<i64> seen = {row.id};  // a close match shares several bands
    for (const auto& d : duplicates) seen.insert(d.id);
    std::vector<std::pair<int, i64>> found;
    for (Cursor c = db().query(CANDIDATES, phashBands(*row.perceptualHash)); c.next();) {
      if (c.isNull(1) || c.sv(1).empty() || !seen.insert(c.i(0)).second) continue;
      if (const int distance = hammingDistance(*row.perceptualHash, c.sv(1)); distance <= 10) found.emplace_back(distance, c.i(0));
    }
    const std::size_t keep = std::min<std::size_t>(12, found.size());
    std::partial_sort(found.begin(), found.begin() + std::ptrdiff_t(keep), found.end());
    for (std::size_t i = 0; i < keep; i++) near.push_back(found[i].second);
  }
  res.json({{"duplicates", written(duplicates)}, {"similar", written(mediaInOrder(near))}});
}

const char* const FOREVER = "max-age=31536000, immutable";

void sendThumbnail(Request& req, Response& res) {
  const MediaRow row = mediaOr404(req.id());
  // With the cache off, a picture is its own thumbnail. A video always needs a frame taken from it.
  if (!thumbnailCacheEnabled() && !row.isVideo()) {
    if (!exists(row.path)) return res.error(404, "Source missing");
    return res.file(row.path, "max-age=3600");
  }
  const std::string thumb = thumbPathFor(row.id);
  if (!exists(thumb)) {
    if (!exists(row.path)) return res.error(404, "Source missing");
    generateThumbnail(row.path, row.id, row.type, row.durationSeconds);
    if (row.isVideo() && !row.spriteFrames) enqueueSpriteCatchUp(row.libraryId);
  }
  // Lists ask with ?v=<thumb_at>, which changes whenever the thumbnail is written again. Any other address
  // for it is checked on each use, which costs a 304.
  const bool current = req.query("v") == std::to_string(row.thumbAt.value_or(0));
  res.file(thumb, current ? FOREVER : "no-cache");
}

void sendSprite(Request& req, Response& res) {
  const MediaRow row = mediaOr404(req.id());
  // Part of the thumbnail cache: with that off, cards keep their still.
  if (!row.isVideo() || !thumbnailCacheEnabled()) return res.error(404, "No preview");
  const std::string sprite = spritePathFor(row.id);
  const bool sourceThere = exists(row.path);
  i64 frames = row.spriteFrames.value_or(0);
  // A source that is offline keeps the sprite it already has, the way its thumbnail does.
  if (sourceThere ? !hasCurrentSprite(row.id, row.path) : !exists(sprite)) {
    if (!sourceThere) return res.error(404, "Source missing");
    if (!generateSprite(row)) return res.error(404, "No preview");
    frames = SPRITE_FRAMES;
  }
  if (!frames) frames = SPRITE_FRAMES;
  char interval[32];
  std::snprintf(interval, sizeof interval, "%.3f", row.durationSeconds.value_or(0) / double(frames));
  res.header("X-Sprite-Frames", std::to_string(frames)).header("X-Sprite-Interval", interval);
  res.file(sprite, req.query("v").value_or("").empty() ? "max-age=3600" : FOREVER);
}

/** Show the file in the system's file manager. */
void reveal(const std::string& path) {
#if defined(_WIN32)
  const char* program = "explorer.exe";
  const std::vector<std::string> args = {"/select," + path};
#elif defined(__APPLE__)
  const char* program = "open";
  const std::vector<std::string> args = {"-R", path};
#else
  const char* program = "xdg-open";
  const std::vector<std::string> args = {dirname(path)};
#endif
  try {
    Child::spawn(program, args, {.discardOutput = true, .ownGroup = true, .track = false});
  } catch (const std::exception&) {
    // A server without a desktop has none.
  }
}

/** An open shorter than this is a skip: counted, every item you flicked past went into the taste profile. */
constexpr double MIN_VIEW_SECONDS = 2;

void noteProgress(Request& req, Response& res) {
  const i64 id = req.id();
  const Input in(req.body());
  const auto progress = in.maybeNumber("progress", {0, 1});
  const bool reported = in.maybeBoolean("view").value_or(false);
  // How long it had been open by then. A client from before this field sends a bare view, which counts.
  const bool view = in.maybeNumber("openSeconds", {.min = 0}).value_or(MIN_VIEW_SECONDS) >= MIN_VIEW_SECONDS && reported;
  const double watched = in.maybeNumber("watchedDelta", {0, 60}).value_or(0);
  // Sent on closing, so one can be much longer than a video's regular tick.
  const double dwelt = in.maybeNumber("dwellDelta", {0, 3600}).value_or(0);
  if (view || progress || watched || dwelt) {
    db().run("UPDATE media SET last_viewed_at = ?, view_progress = COALESCE(?, view_progress), view_count = view_count + ?,"
             " watched_seconds = watched_seconds + ?, dwell_seconds = dwell_seconds + ? WHERE id = ?",
             nowMs(), progress, view, watched, dwelt, id);
    bumpTasteVersion();
  }
  res.json({{"ok", true}});
}

// --- Tags, likes, names -----------------------------------------------------------------------------------

/** The tag names in a list of a request body; missing is none. */
std::vector<std::string> tagNames(const Input& in, const char* key) {
  if (!in.has(key)) return {};
  auto raw = in.texts(key);
  for (const auto& name : raw)
    if (name.empty()) Input::fail(key, "Must not be empty");
  return tagList(raw);
}

struct TagEdit {
  std::vector<i64> add, remove;
  TagEdit(const std::vector<std::string>& addNames, const std::vector<std::string>& removeNames, const std::string& category) {
    for (const auto& name : addNames) add.push_back(upsertTag(name, category));
    for (const auto& name : removeNames)
      if (const auto id = findTag(name)) remove.push_back(resolveSibling(*id));
  }
  void apply(i64 mediaId) const {
    for (const i64 tagId : add) {
      linkTag(mediaId, tagId, TagSource::User);
      clearVeto(mediaId, tagId);
    }
    for (const i64 tagId : remove) unlinkTag(mediaId, tagId);
  }
  /** Settle what these items' other tags imply, and count again. */
  void finish(const std::vector<i64>& mediaIds) const {
    auto touched = recomputeImplied(mediaIds);
    touched.insert(touched.end(), add.begin(), add.end());
    touched.insert(touched.end(), remove.begin(), remove.end());
    refreshUsageCounts(touched);
  }
};

void editTags(Request& req, Response& res) {
  const i64 id = mediaOr404(req.id()).id;
  const Input in(req.body());
  const auto add = tagNames(in, "add"), remove = tagNames(in, "remove");
  const std::string category = in.maybeOneOf("category", SAKUYA_TAG_CATEGORIES).value_or("user");
  // Changes what a tag is everywhere: { name: category }.
  std::vector<std::pair<std::string, std::string>> categories;
  if (in.has("setCategory")) {
    const Input set(in.raw("setCategory"));
    for (const auto& [name, _] : in.raw("setCategory").items()) categories.emplace_back(normalizeTagName(name), set.oneOf(name, SAKUYA_TAG_CATEGORIES));
  }
  db().transaction([&] {
    const TagEdit edit(add, remove, category);
    rewritingLinks(id, [&] {
      edit.apply(id);
      edit.finish({id});
    });
    for (const auto& [name, to] : categories) db().run("UPDATE tags SET category = ? WHERE name = ?", to, name);
  });
  res.json(detailOf(id));
}

void editTagsBatch(Request& req, Response& res) {
  const Input in(req.body());
  const auto ids = in.ids("ids", 1, 5000);
  const auto add = tagNames(in, "add"), remove = tagNames(in, "remove");
  const std::string category = in.maybeOneOf("category", SAKUYA_TAG_CATEGORIES).value_or("user");
  if (add.empty() && remove.empty()) return res.error(400, "Nothing to add or remove");
  const auto rows = mediaRowsByIds(ids);
  BulkResult result;
  db().transaction([&] {
    const TagEdit edit(add, remove, category);
    std::vector<i64> found;
    for (const i64 id : ids) {
      if (!rows.count(id)) {
        result.fail(id, "Not found");
        continue;
      }
      rewritingLinks(id, [&] { edit.apply(id); });
      found.push_back(id);
      result.updated++;
    }
    edit.finish(found);
  });
  res.json(result.json());
}

void setLiked(const std::vector<i64>& ids, bool liked) {
  // One time for all of them: they were liked by one action, and stay together under "liked at".
  const auto at = liked ? std::optional(nowMs()) : std::nullopt;
  db().transaction([&] {
    for (const auto& part : chunked(ids, ID_CHUNK))
      db().run("UPDATE media SET liked = ?, liked_at = ? WHERE id IN (" + placeholders(part.size()) + ")", liked, at, part);
  });
  bumpTasteVersion();
}

void likeBatch(Request& req, Response& res) {
  const Input in(req.body());
  const auto ids = in.ids("ids", 1, 5000);
  const bool liked = in.boolean("liked");
  const auto rows = mediaRowsByIds(ids);
  BulkResult result;
  std::vector<i64> found;
  for (const i64 id : ids) {
    if (rows.count(id)) found.push_back(id);
    else result.fail(id, "Not found");
  }
  setLiked(found, liked);
  result.updated = static_cast<i64>(found.size());
  res.json(result.json());
}

/** The bare file name a client asked to rename to, or "" when it names no file. */
std::string safeFilename(const std::string& filename) {
  const std::string name = basename(trim(filename));
  return name == "." || name == ".." || contains(name, std::string_view("\0", 1)) ? "" : name;
}

/**
 * Whether renaming `from` to `to` would land on another file. Where case makes no difference (Windows,
 * macOS), renaming photo.JPG to photo.jpg finds the source itself under the new name.
 */
bool nameTaken(const std::string& from, const std::string& to) {
  const auto target = statFile(to);
  if (!target) return false;
  if (toLower(from) != toLower(to)) return true;
  const auto source = statFile(from);
  return !source || source->device != target->device || source->inode != target->inode;
}

/** A media row owns the path, which it can with the file gone from disk. */
bool pathIndexed(const std::string& path) { return db().getInt("SELECT 1 FROM media WHERE path = ?", path).has_value(); }

/** Move the file and its row together. The file goes back when the row can't follow. */
void renameMedia(i64 id, const std::string& from, const std::string& to) {
  renameFile(from, to);
  try {
    db().run("UPDATE media SET path = ?, filename = ? WHERE id = ?", to, basename(to), id);
  } catch (...) {
    renameFile(to, from);
    throw;
  }
}

void renameOne(Request& req, Response& res) {
  const MediaRow row = mediaOr404(req.id());
  const std::string name = safeFilename(Input(req.body()).text("filename", 1));
  if (name.empty()) return res.error(400, "Invalid filename");
  if (name != row.filename) {
    const std::string to = joinPath(dirname(row.path), name);
    if (nameTaken(row.path, to)) return res.error(409, "A file with that name already exists");
    if (pathIndexed(to)) return res.error(409, "Another item already has that name");
    if (!exists(row.path)) return res.error(404, "Source file missing");
    renameMedia(row.id, row.path, to);
  }
  res.json(detailOf(row.id));
}

void renameBatch(Request& req, Response& res) {
  struct Item {
    i64 id;
    std::string name;
  };
  std::vector<Item> items;
  std::vector<i64> ids;
  const Input in(req.body());
  const Json& list = in.raw("items");
  if (!list.is_array() || list.empty() || list.size() > 5000) Input::fail("items", "Expected a list of 1 to 5000");
  for (const auto& raw : list) {
    const Input item(raw);
    ids.push_back(item.integer("id"));
    items.push_back({ids.back(), item.text("filename", 1)});
  }

  // Every new name is checked before anything moves, also against the others in this batch.
  struct Move {
    i64 id;
    std::string from, to;
  };
  std::vector<Move> moves;
  std::unordered_set<std::string> claimed;
  const auto rows = mediaRowsByIds(ids);
  BulkResult result;
  for (const auto& item : items) {
    const auto it = rows.find(item.id);
    if (it == rows.end()) {
      result.fail(item.id, "Not found");
      continue;
    }
    const MediaRow& row = it->second;
    const std::string name = safeFilename(item.name);
    if (name == row.filename) continue;
    const std::string to = joinPath(dirname(row.path), name);
    if (name.empty()) result.fail(item.id, "Invalid filename");
    else if (!exists(row.path)) result.fail(item.id, "Source file missing");
    else if (claimed.count(to)) result.fail(item.id, "Two files would end up with the same name");
    // A swap (a to b while b goes to a) ends here too: refusing is safer than a dance of renames.
    else if (nameTaken(row.path, to)) result.fail(item.id, "A file with that name already exists");
    else if (pathIndexed(to)) result.fail(item.id, "Another item already has that name");
    else {
      claimed.insert(to);
      moves.push_back({item.id, row.path, to});
    }
  }
  for (const auto& move : moves) {
    try {
      renameMedia(move.id, move.from, move.to);
      result.updated++;
    } catch (const std::exception& err) {
      result.fail(move.id, err.what());
    }
  }
  res.json(result.json());
}

}  // namespace

void registerMediaRoutes(Router& router) {
  router.get("/api/media", listMedia);
  // Fixed names before /api/media/:id, which would read them as an id.
  router.get("/api/media/ids", listIds);
  router.get("/api/media/duplicates", listDuplicates);

  router.post("/api/media/delete-batch", [](Request& req, Response& res) {
    const auto ids = Input(req.body()).ids("ids", 1);
    auto rows = mediaRowsByIds(ids);
    std::vector<MediaRow> found;
    for (const i64 id : ids)
      if (auto it = rows.find(id); it != rows.end()) {
        found.push_back(std::move(it->second));
        rows.erase(it);
      }
    auto outcome = trashMedia(found);
    res.json({{"ok", true}, {"deleted", outcome.removed.size()}, {"failed", std::move(outcome.failed)}});
  });
  // A selection can hold items the grid never loaded, so what asks about it gets their names here.
  router.post("/api/media/by-ids", [](Request& req, Response& res) { res.json(written(mediaInOrder(Input(req.body()).ids("ids", 1, 5000)))); });
  router.post("/api/media/tags-summary", [](Request& req, Response& res) {
    const auto ids = Input(req.body()).ids("ids", 1, 5000);
    res.json(db().rows("SELECT t.name, t.category, t.display_name AS displayName, COUNT(*) AS count"
                       " FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id IN (" + placeholders(ids.size()) +
                           ") GROUP BY t.id ORDER BY count DESC, t.name",
                       ids));
  });
  router.post("/api/media/tags-batch", editTagsBatch);
  router.post("/api/media/like-batch", likeBatch);
  router.post("/api/media/rename-batch", renameBatch);
  router.post("/api/media/retag-batch", [](Request& req, Response& res) {
    const auto ids = Input(req.body()).ids("ids", 1, 5000);
    if (!modelReady()) return res.error(409, "Tagger model not downloaded");
    const auto rows = mediaRowsByIds(ids);
    std::vector<i64> found;
    for (const i64 id : ids)
      if (rows.count(id)) found.push_back(id);
    if (found.empty()) return res.error(404, "Not found");
    res.json({{"job", enqueueTagJob(found, "AI tag: " + std::to_string(found.size()) + " selected")}});
  });
  router.post("/api/media/thumbnails-batch", [](Request& req, Response& res) {
    res.json({{"job", enqueueThumbnailRegenerate(Input(req.body()).ids("ids", 1, 5000))}});
  });

  router.get("/api/media/:id", [](Request& req, Response& res) { res.json(detailOf(req.id())); });
  router.get("/api/media/:id/file", [](Request& req, Response& res) {
    const MediaRow row = mediaOr404(req.id());
    if (!exists(row.path)) return res.error(404, "Not found");
    res.file(row.isVideo() ? playablePathFor(row.id, row.path) : row.path, "max-age=3600");
  });
  router.patch("/api/media/:id/rename", renameOne);
  router.del("/api/media/:id", [](Request& req, Response& res) {
    const auto outcome = trashMedia({mediaOr404(req.id())});
    if (!outcome.failed.empty()) return res.error(500, outcome.failed[0]["error"].get<std::string>());
    res.json({{"ok", true}});
  });
  router.post("/api/media/:id/reveal", [](Request& req, Response& res) {
    const MediaRow row = mediaOr404(req.id());
    if (!exists(row.path)) return res.error(404, "Not found");
    reveal(row.path);
    res.json({{"ok", true}});
  });
  router.get("/api/media/:id/thumbnail", sendThumbnail);
  router.get("/api/media/:id/sprite", sendSprite);
  router.post("/api/media/:id/thumbnail/regenerate", [](Request& req, Response& res) {
    const MediaRow row = mediaOr404(req.id());
    if (!exists(row.path)) return res.error(404, "Source missing");
    generateThumbnail(row.path, row.id, row.type, row.durationSeconds);
    if (row.isVideo() && thumbnailCacheEnabled()) background("sprite", [row] { generateSprite(row); });
    res.json({{"ok", true}});
  });
  router.patch("/api/media/:id/tags", editTags);
  router.patch("/api/media/:id/like", [](Request& req, Response& res) {
    const i64 id = mediaOr404(req.id()).id;
    setLiked({id}, Input(req.body()).boolean("liked"));
    res.json(detailOf(id));
  });
  router.get("/api/media/:id/similar", similarTo);
  router.post("/api/media/:id/retag", [](Request& req, Response& res) {
    const MediaRow row = mediaOr404(req.id());
    if (!modelReady()) return res.error(409, "Tagger model not downloaded");
    res.json({{"job", enqueueTagJob({row.id}, "AI tag: " + row.filename, row.libraryId)}});
  });
  router.patch("/api/media/:id/progress", noteProgress);
}

}  // namespace sakuya
