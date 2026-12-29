#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>

#include "app/database.hpp"
#include "app/enums.hpp"
#include "app/settings.hpp"
#include "core/validate.hpp"
#include "lib/discoverShelves.hpp"
#include "lib/diversify.hpp"
#include "lib/idSets.hpp"
#include "lib/media.hpp"
#include "routes/routes.hpp"
#include "services/models.hpp"

namespace sakuya {
namespace {

// --- Tuning --------------------------------------------------------------------------------------------
// Values were picked with the metrics of apps/server/scripts/discover-eval.ts.

/** How many of the strongest profile tags get expanded into their co-occurring neighbours. */
constexpr std::size_t SEED_TAGS = 10;
/** Neighbour tags enter the profile at this fraction of the weakest seed tag's weight. */
constexpr double ADJACENT_SHARE = 0.35;
/** A neighbour needs at least this many co-occurrences before it counts as related, not noise. */
constexpr int MIN_CO_OCCURRENCE = 2;
constexpr std::size_t MAX_PROFILE_TAGS = 120;
/**
 * Added to a tag's occurrence count before dividing engagement by it. Engagement per occurrence is what
 * stops a tag that is on half the library ("solo", "1girl") from riding along on every item; the constant
 * keeps a tag seen exactly once from outranking everything on the strength of a single like.
 */
constexpr double TAG_SMOOTHING = 8;
/** Already-seen media keeps its score but at this fraction, so it sinks without disappearing. */
constexpr double SEEN_FACTOR = 0.4;
/**
 * Engagement a "Not interested" takes away from each of the item's tags, against 5 for a like. Small on
 * purpose: hiding one picture says little about every tag on it.
 */
constexpr double HIDE_PENALTY = 1.5;
/**
 * An item scores the sum of its best profile weights, this many. Summing every match let an item tagged
 * forty times outrank one with five tags you clearly like.
 */
constexpr int TOP_TAGS = 5;
/** Engagement loses half its weight in this time, so taste can move on. */
constexpr double HALF_LIFE_MS = 60 * 86'400'000.0;
/** Near-duplicates are kept 60 items apart: one per page. */
constexpr DiversifyOptions FEED_VARIETY{.window = 20, .folderCap = 4, .reasonCap = 5, .dupDistance = 6, .dupWindow = 60, .lookahead = 200};
constexpr double BOOST_FACTOR = 2;
/** Half was too gentle: a tag at the reason cap stopped being the credited one, and showed up more often than before. */
constexpr double LESS_FACTOR = 0.25;
/** Boosting makes the tag the credited reason on more cards, and at the plain cap that held its share flat. */
constexpr int BOOSTED_REASON_CAP = 10;
/** A tag on at most 1 in this many items counts as distinctive. */
constexpr double LIKE_DISTINCTIVE = 10;
/** Distinctive-tag leaders ranked again with every shared tag, per result kept. */
constexpr std::size_t LIKE_RERANK = 10;
constexpr double LIKE_FUSE_K = 20;

using Ids = std::vector<std::int32_t>;

std::size_t mediaIdLimit() { return static_cast<std::size_t>(db().count("SELECT MAX(id) FROM media")) + 1; }

IdSetPtr taggedWith(i64 tagId) { return idSet({"SELECT media_id AS id FROM media_tags WHERE tag_id = ?", {tagId}, CHANGED_LINKS}); }

/** Hidden media and media with a muted tag; one can be in it twice. */
std::vector<i64> blockedMedia() {
  auto out = db().ids("SELECT media_id FROM media_feedback WHERE kind = 'hidden'");
  // By tag, from the kept sets: as one join SQLite walks every media_tags row.
  for (const i64 tag : db().ids("SELECT t.id FROM tag_preferences p CROSS JOIN tags t ON t.name = p.tag WHERE p.mode = 'mute'")) {
    const IdSetPtr tagged = taggedWith(tag);
    out.insert(out.end(), tagged->ids().begin(), tagged->ids().end());
  }
  return out;
}

// --- Taste profile ---------------------------------------------------------------------------------------

enum class Mode : std::uint8_t { None, Boost, Less, Mute };
constexpr const char* MODE_NAMES[] = {"", "boost", "less", "mute"};
constexpr double MODE_FACTORS[] = {1, BOOST_FACTOR, LESS_FACTOR, 0};

struct ProfileTag {
  i64 tagId = 0;
  std::string name;
  /** After the user's tag preferences; 0 for a muted tag. */
  double weight = 0;
  /** From engagement alone, what the taste panel's bars show. */
  double base = 0;
  /** Reached through co-occurrence rather than direct engagement. */
  bool related = false;
  Mode mode = Mode::None;
};
using Profile = std::vector<ProfileTag>;

/** The preferences on tags that exist, by tag id. */
std::unordered_map<i64, Mode> tagModes() {
  std::unordered_map<i64, Mode> out;
  for (Cursor c = db().query("SELECT t.id, p.mode FROM tag_preferences p JOIN tags t ON t.name = p.tag"); c.next();)
    for (const Mode mode : {Mode::Boost, Mode::Less, Mode::Mute})
      if (c.sv(1) == MODE_NAMES[int(mode)]) out[c.i(0)] = mode;
  return out;
}

/** How many items carry each tag, by tag id. A like or a view changes the profile but not this, so it is kept. */
using Usage = std::shared_ptr<const std::vector<std::int32_t>>;
Usage tagUsage() {
  return cachedUntil<Usage>("tag usage", CHANGED_LINKS, [] {
    auto usage = std::make_shared<std::vector<std::int32_t>>();
    for (Cursor c = db().query("SELECT tag_id, COUNT(*) FROM media_tags GROUP BY tag_id"); c.next();) {
      usage->resize(static_cast<std::size_t>(c.i(0)) + 1);
      usage->back() = static_cast<std::int32_t>(c.i(1));
    }
    return Usage(usage);
  });
}
double usesOf(const Usage& usage, i64 tagId) { return static_cast<std::size_t>(tagId) < usage->size() ? (*usage)[static_cast<std::size_t>(tagId)] : 0; }

/** A sum as SQLite's SUM makes it, with the rounding error carried along: weights that tie have to tie to the last bit. */
struct Sum {
  double sum = 0, error = 0;
  void add(double v) {
    const double t = sum + v;
    error += std::fabs(sum) > std::fabs(v) ? (sum - t) + v : (v - t) + sum;
    sum = t;
  }
  double value() const { return sum + error; }
};

/**
 * Engagement by tag id: every item the user liked, opened or hid counts towards each of its tags. Each
 * signal ages from its own timestamp: the like from when it was given, views, watch time and dwell from the
 * last time the item was opened. A like without a date predates liked_at and counts as fresh.
 */
std::vector<Sum> engagementByTag() {
  const i64 now = nowMs();
  const auto decay = [now](const std::optional<i64>& at) { return std::pow(0.5, double(std::max<i64>(now - at.value_or(now), 0)) / HALF_LIFE_MS); };
  std::vector<Sum> out(static_cast<std::size_t>(db().count("SELECT MAX(id) FROM tags")) + 1);
  i64 current = -1;
  double value = 0;
  // CROSS JOIN pins the plan to start from the few engaged media and reach their tags by primary key; left
  // to itself SQLite walks every media_tags row. The filter is on media columns only for the same reason.
  Cursor c = db().query(
      "SELECT m.id, mt.tag_id, m.liked, m.liked_at, m.view_count, m.watched_seconds, m.dwell_seconds, m.last_viewed_at, f.at"
      " FROM media m CROSS JOIN media_tags mt ON mt.media_id = m.id"
      " LEFT JOIN media_feedback f ON f.media_id = m.id AND f.kind = 'hidden'"
      " WHERE m.id IN (SELECT id FROM media INDEXED BY media_engaged_idx WHERE " SAKUYA_ENGAGED
      " UNION SELECT media_id FROM media_feedback WHERE kind = 'hidden')");
  while (c.next()) {
    if (const i64 id = c.i(0); id != current) {
      current = id;
      value = c.isNull(8) ? double(c.i(2)) * 5.0 * decay(c.oi(3)) +
                                (double(std::min<i64>(c.i(4), 8)) * 0.6 + std::min(c.d(5) / 60.0, 10.0) * 0.5 + std::min(c.d(6) / 20.0, 10.0) * 0.5) *
                                    decay(c.oi(7))
                          : -HIDE_PENALTY * decay(c.oi(8));
    }
    if (const auto tag = static_cast<std::size_t>(c.i(1)); tag < out.size()) out[tag].add(value);
  }
  return out;
}

/** Strongest first, `MAX_PROFILE_TAGS` at most, with their names. */
Profile strongest(Profile tags) {
  std::stable_sort(tags.begin(), tags.end(), [](const ProfileTag& a, const ProfileTag& b) { return a.weight != b.weight ? a.weight > b.weight : a.base > b.base; });
  Profile out;
  for (auto& tag : tags) {
    if (out.size() == MAX_PROFILE_TAGS) break;
    auto name = db().getText("SELECT name FROM tags WHERE id = ?", tag.tagId);
    if (!name) continue;
    tag.name = std::move(*name);
    out.push_back(std::move(tag));
  }
  return out;
}

struct CoTag {
  i64 tagId;
  double co;
};
/** Tags found on the same items as any of `seeds`, and how often. Kept while the strongest tags stay the same. */
using CoTags = std::shared_ptr<const std::vector<CoTag>>;
CoTags coOccurring(std::vector<i64> seeds) {
  std::sort(seeds.begin(), seeds.end());
  return cachedUntil<CoTags>("co-occurring " + joinIds(seeds), CHANGED_LINKS, [&] {
    // By media id: how many of the seeds it carries, which is how often each of its tags counts. Counted here
    // because SQLite's GROUP BY sorts every pair, most of a second on 40,000 items.
    std::vector<std::uint8_t> carried(mediaIdLimit());
    Ids media;
    for (const i64 seed : seeds)
      for (const auto id : taggedWith(seed)->ids()) {
        const auto at = static_cast<std::size_t>(id);
        if (at < carried.size() && !carried[at]++) media.push_back(id);
      }
    std::sort(media.begin(), media.end());
    std::vector<std::int64_t> count(static_cast<std::size_t>(db().count("SELECT MAX(id) FROM tags")) + 1);
    for (Cursor c = db().query("SELECT mt.media_id, mt.tag_id FROM json_each(?) j CROSS JOIN media_tags mt ON mt.media_id = j.value", "[" + joinIds(media) + "]"); c.next();)
      if (const auto tag = static_cast<std::size_t>(c.i(1)); tag < count.size()) count[tag] += carried[static_cast<std::size_t>(c.i(0))];
    // A seed isn't next to itself.
    for (const i64 seed : seeds) count[static_cast<std::size_t>(seed)] -= std::int64_t(taggedWith(seed)->size());
    auto out = std::make_shared<std::vector<CoTag>>();
    for (std::size_t tag = 0; tag < count.size(); tag++)
      if (count[tag] >= MIN_CO_OCCURRENCE) out->push_back({i64(tag), double(count[tag])});
    return CoTags(out);
  });
}

/**
 * The taste profile: every tag on media the user engaged with, scored by engagement per occurrence, "when
 * this tag shows up, how much do you actually engage?", so what is distinctive outranks what is merely
 * common. Hidden items count against their tags, and the user's preferences scale the result.
 */
Profile buildProfile() {
  const auto modes = tagModes();
  const auto tagOf = [&](i64 id, double base, bool related) {
    const auto it = modes.find(id);
    const Mode mode = it == modes.end() ? Mode::None : it->second;
    return ProfileTag{.tagId = id, .name = {}, .weight = base * MODE_FACTORS[int(mode)], .base = base, .related = related, .mode = mode};
  };
  const auto engagement = engagementByTag();
  const Usage usage = tagUsage();
  Profile tags;
  for (std::size_t id = 0; id < engagement.size(); id++)
    if (const double base = engagement[id].value() / (usesOf(usage, i64(id)) + TAG_SMOOTHING); base > 0) tags.push_back(tagOf(i64(id), base, false));
  Profile profile = strongest(std::move(tags));

  // Muted tags stay in the list so the taste panel can show them, but seed nothing.
  std::vector<i64> seeds;
  double weakest = 0;
  for (const auto& t : profile)
    if (t.weight > 0 && seeds.size() < SEED_TAGS) seeds.push_back(t.tagId), weakest = t.weight;
  if (seeds.empty()) return profile;

  // What else shows up next to the top tags, so the feed doesn't collapse into one tag repeated 60 times.
  // By affinity, the share of a tag's uses that sit next to a tag you like: raw co-occurrence only finds
  // whatever is most common. Anchored to the weakest seed, so a tag that always travels with your taste
  // competes with your mid-tier matches instead of outranking your favourites.
  std::unordered_set<i64> known;
  for (const auto& t : profile) known.insert(t.tagId);
  Profile neighbours;
  for (const auto& [id, co] : *coOccurring(seeds))
    if (!known.contains(id)) neighbours.push_back(tagOf(id, co / std::max(usesOf(usage, id), 1.0) * weakest * ADJACENT_SHARE, true));
  for (auto& t : strongest(std::move(neighbours))) profile.push_back(std::move(t));
  return profile;
}

/**
 * The profile is the same for every request until engagement or tags change. Two guards, because they fail
 * in different directions: the version counter makes writes through the API visible at once, and the time
 * limit catches everything else, such as a scan or a tag job.
 */
constexpr i64 PROFILE_TTL_MS = 60'000;
bool isCurrent(i64 version, i64 builtAt) { return version == tasteVersion() && nowMs() - builtAt < PROFILE_TTL_MS; }

/** The profile without the per-item scores, which only the feed needs. */
std::shared_ptr<const Profile> currentProfile() {
  static std::shared_ptr<const Profile> profile;
  static i64 version = 0, builtAt = 0;
  if (!profile || !isCurrent(version, builtAt)) {
    version = tasteVersion();
    builtAt = nowMs();
    profile = std::make_shared<const Profile>(buildProfile());
  }
  return profile;
}

// --- Snapshots -------------------------------------------------------------------------------------------

/** Opened before the snapshot was built. */
constexpr std::uint8_t SEEN = 1;
/** Kept off every Discover list: hidden items and everything carrying a muted tag. */
constexpr std::uint8_t BLOCKED = 2;

/**
 * Every item scored under one profile. A page cursor carries the id of the snapshot that ordered it: a like,
 * or a video playing in the viewer, re-scores the feed, and the next page of a scroll would repeat or skip
 * items. Recent ones are kept so that a scroll finishes on the order it started with.
 */
struct Snapshot {
  i64 id = 0;
  std::shared_ptr<const Profile> profile;
  /** The tags that count, strongest first. */
  Profile credits;
  /** Best raw score any item reaches; brings taste into 0..1. */
  double maxScore = 1;
  // By media id.
  /** The summed weight of its TOP_TAGS strongest profile tags. */
  std::vector<double> raw;
  /** 1 + the index in `credits` of its strongest profile tag, 0 without one. */
  std::vector<std::uint16_t> credit;
  std::vector<std::uint8_t> flags;
  i64 builtAt = 0;
  i64 version = 0;

  bool blocked(i64 id) const { return static_cast<std::size_t>(id) < flags.size() && flags[static_cast<std::size_t>(id)] & BLOCKED; }
  const ProfileTag* creditOf(i64 id) const {
    const std::size_t at = static_cast<std::size_t>(id) < credit.size() ? credit[static_cast<std::size_t>(id)] : 0;
    return at ? &credits[at - 1] : nullptr;
  }
};
using SnapshotPtr = std::shared_ptr<const Snapshot>;

SnapshotPtr buildSnapshot() {
  static i64 nextId = 1;
  auto snap = std::make_shared<Snapshot>();
  snap->profile = currentProfile();
  snap->builtAt = nowMs();
  const std::size_t size = mediaIdLimit();
  snap->raw.resize(size);
  snap->credit.resize(size);
  snap->flags.resize(size);
  for (const auto& t : *snap->profile)
    if (t.weight > 0) snap->credits.push_back(t);
  // Equal weights go to the lower tag id, so the credit can't flip between rebuilds.
  std::sort(snap->credits.begin(), snap->credits.end(), [](const ProfileTag& a, const ProfileTag& b) { return a.weight != b.weight ? a.weight > b.weight : a.tagId < b.tagId; });

  // The tags come strongest first, so the first to reach an item is the one its card credits, and an item is
  // done after TOP_TAGS.
  std::vector<std::uint8_t> counted(size);
  double best = 0;
  for (std::size_t i = 0; i < snap->credits.size(); i++) {
    const double weight = snap->credits[i].weight;
    const IdSetPtr tagged = taggedWith(snap->credits[i].tagId);
    for (const std::int32_t media : tagged->ids()) {
      const auto id = static_cast<std::size_t>(media);
      if (id >= size || counted[id] >= TOP_TAGS) continue;
      if (!counted[id]++) snap->credit[id] = static_cast<std::uint16_t>(i + 1);
      snap->raw[id] += weight;
      best = std::max(best, snap->raw[id]);
    }
  }
  if (best > 0) snap->maxScore = best;

  // Two queries, each with its index: joined by OR they read every media row.
  for (Cursor c = db().query("SELECT id FROM media WHERE last_viewed_at <= ?", snap->builtAt); c.next();) snap->flags[static_cast<std::size_t>(c.i(0))] |= SEEN;
  for (Cursor c = db().query("SELECT id FROM media WHERE last_viewed_at IS NULL AND view_count > 0"); c.next();)
    snap->flags[static_cast<std::size_t>(c.i(0))] |= SEEN;
  for (const i64 id : blockedMedia())
    if (static_cast<std::size_t>(id) < size) snap->flags[static_cast<std::size_t>(id)] |= BLOCKED;
  snap->id = nextId++;
  snap->version = tasteVersion();
  return snap;
}

/** By id, so oldest first. */
std::map<i64, SnapshotPtr> snapshots;
constexpr std::size_t KEPT_SNAPSHOTS = 8;

SnapshotPtr currentSnapshot() {
  if (!snapshots.empty())
    if (const auto& last = snapshots.rbegin()->second; isCurrent(last->version, last->builtAt)) return last;
  SnapshotPtr snap = buildSnapshot();
  snapshots[snap->id] = snap;
  while (snapshots.size() > KEPT_SNAPSHOTS) snapshots.erase(snapshots.begin());
  return snap;
}

// --- Ranking ----------------------------------------------------------------------------------------------

/**
 * The feed's sort key under one snapshot: taste mixed with a seeded random value per item, so the surprise
 * setting is just a ratio and the order is the same chunk after chunk. Shelves rank with it too, so a shelf
 * and its "See all" page agree. Whether an item was seen is judged as of the snapshot: read live, opening
 * an item sank it below the stream's tail and the same scroll served it again.
 */
struct RankKey {
  const Snapshot& snap;
  double surprise;
  ShuffleKey random;
  double operator()(i64 id) const {
    const auto at = static_cast<std::size_t>(id);
    double taste = 0;  // media added since has no score yet
    if (at < snap.raw.size()) taste = std::min(snap.raw[at] / snap.maxScore, 1.0) * (snap.flags[at] & SEEN ? SEEN_FACTOR : 1);
    return (1 - surprise) * taste + surprise * (double(random(id)) / double(SHUFFLE_RANGE));
  }
};

/** The media a feed or shelf ranks: of one type, on a shelf, and not blocked. */
Ids candidates(const Snapshot& snap, const std::optional<std::string>& type, const ShelfDef* shelf) {
  // Also what keeps out a tag link that outlived its media row.
  const IdSetPtr pool = type ? matchingMedia({}, {"m.type = ?"}, {*type}) : allMedia();
  Ids out;
  const auto keep = [&](const Ids& ids, auto fits) {
    for (const auto id : ids)
      if (!snap.blocked(id) && fits(id)) out.push_back(id);
  };
  if (!shelf) {
    out.reserve(pool->size());
    keep(pool->ids(), [](auto) { return true; });
    return out;
  }
  IdSet engaged;
  if (shelf->unseen)
    engaged = selectIds("SELECT id FROM media INDEXED BY media_engaged_idx WHERE (" SAKUYA_ENGAGED ") AND (liked = 1 OR view_count > 0)", {});
  if (shelf->from == ShelfDef::Related) {
    keep(pool->ids(), [&](auto id) {
      const auto* credit = snap.creditOf(id);
      return credit && credit->related && !engaged.has(id);
    });
    return out;
  }
  const auto fits = [&](auto id) { return pool->has(id) && !engaged.has(id); };
  if (shelf->from == ShelfDef::Tag) keep(taggedWith(shelf->tagId)->ids(), fits);
  else keep(selectIds("SELECT id FROM media WHERE " + shelf->where, shelf->params).ids(), fits);
  return out;
}

/** Hands `ranked` to the variety pass, without those in `skip`. */
void pushRanked(Diversifier& to, const Snapshot& snap, const std::vector<Ranked>& ranked, std::optional<int> boostedCap,
                const std::unordered_set<i64>& skip = {}) {
  Ids ids;
  for (const auto& r : ranked)
    if (!skip.contains(r.id)) ids.push_back(static_cast<std::int32_t>(r.id));
  // The list drives the join, so the rows come in its order.
  for (Cursor c = db().query("SELECT m.id, m.path, m.perceptual_hash FROM json_each(?) j CROSS JOIN media m ON m.id = j.value", "[" + joinIds(ids) + "]"); c.next();) {
    const ProfileTag* credit = snap.creditOf(c.i(0));
    to.push({.id = c.i(0),
             .folder = to.folder(folderOf(c.sv(1))),
             .reason = credit ? static_cast<std::int32_t>(credit - snap.credits.data()) : -1,
             .hash = hashBits(c.sv(2)),
             .reasonCap = credit && credit->mode == Mode::Boost ? boostedCap : std::nullopt});
  }
}

struct Reason {
  /** Null for none. */
  const std::string* tag = nullptr;
  bool related = false;
};
/** The media in `ids`, in that order, each with the tag its card credits. */
template <class ReasonOf>
Json withReasons(const std::vector<i64>& ids, ReasonOf reasonOf) {
  Json out = Json::array();
  for (auto& item : mediaInOrder(ids)) {
    const Reason reason = reasonOf(item.front().template get<i64>());
    if (reason.tag) item["reasonTag"] = *reason.tag;
    if (reason.related) item["reasonRelated"] = true;
    out.push_back(std::move(item));
  }
  return out;
}
auto creditIn(const Snapshot& snap) {
  return [&snap](i64 id) {
    const ProfileTag* credit = snap.creditOf(id);
    return credit ? Reason{&credit->name, credit->related} : Reason{};
  };
}

// --- Feed -------------------------------------------------------------------------------------------------

/**
 * What a scroll walks: the ranked order passed through the variety rules, which move items to later slots. A
 * cursor can't describe "past this key, except these deferred items", so the varied order is built as one
 * stream per snapshot and query, and the cursor is an offset into it. It depends on nothing but those two,
 * so it can be dropped and built again. Built as far as it is read: most pages are served from candidates
 * an earlier page already fetched.
 */
struct FeedStream {
  std::string key;
  i64 snapshot = 0;
  Diversifier diversifier{FEED_VARIETY};
  /** What it ranks; looked up along with the first chunk. */
  std::optional<Ids> pool;
  /** The last item ranked; the next chunk starts below it. */
  std::optional<Ranked> after;
  bool exhausted = false;
  std::vector<i64> served;
};
/** Least recently used first. */
std::vector<std::unique_ptr<FeedStream>> streams;
constexpr std::size_t KEPT_STREAMS = 16;

/** The stream of `key`, now the last used. `fresh` starts it over. */
FeedStream& streamOf(const std::string& key, i64 snapshot, bool fresh) {
  std::unique_ptr<FeedStream> stream;
  const auto it = std::find_if(streams.begin(), streams.end(), [&](const auto& s) { return s->key == key; });
  if (it != streams.end()) {
    if (!fresh) stream = std::move(*it);
    streams.erase(it);
  }
  if (!stream) {
    stream = std::make_unique<FeedStream>();
    stream->key = key;
    stream->snapshot = snapshot;
  }
  streams.push_back(std::move(stream));
  if (streams.size() > KEPT_STREAMS) streams.erase(streams.begin());
  std::erase_if(streams, [](const auto& s) { return !snapshots.contains(s->snapshot); });
  return *streams.back();
}

Json discoverFeed(const Input& in) {
  const auto type = in.maybeOneOf("type", SAKUYA_MEDIA_TYPES);
  // 0 is a pure taste match, 1 pure random. The page offers 0.1, 0.3 and 0.6; any value works.
  const double surprise = in.maybeNumber("surprise", {0, 1}).value_or(0.3);
  const std::string shelfId = in.maybeText("shelf").value_or("");
  const i64 seed = in.maybeInteger("seed").value_or(1);
  const std::string cursor = in.maybeText("cursor").value_or("");
  const auto limit = static_cast<std::size_t>(in.maybeInteger("limit", {1, 200}).value_or(60));

  std::size_t offset = 0;
  SnapshotPtr snap;
  if (!cursor.empty()) {
    const Json parts = decodeCursor(cursor);
    const double at = parts.size() > 1 && parts[0].is_number() && parts[1].is_number() ? parts[0].get<double>() : -1;
    if (at < 0 || at != std::floor(at)) throw HttpError(400, "Invalid cursor");
    offset = static_cast<std::size_t>(std::min(at, 1e15));
    if (const auto it = snapshots.find(static_cast<i64>(std::clamp(parts[1].get<double>(), 0.0, 1e15))); it != snapshots.end()) snap = it->second;
  }
  std::optional<ShelfDef> shelf;
  if (!shelfId.empty() && !(shelf = shelfById(shelfId))) throw HttpError(404, "Shelf not found");
  // A cursor whose snapshot is gone goes on with the current one: the rest of that scroll may repeat or miss
  // a few items, but only after 8 rebuilds.
  if (!snap) snap = currentSnapshot();
  const RankKey key{*snap, surprise, ShuffleKey(seed)};

  // A first page always starts a new stream, so that media added since shows up.
  FeedStream& stream = streamOf(std::to_string(snap->id) + '|' + type.value_or("") + '|' + numberText(surprise) + '|' +
                                    std::to_string(seed % i64(SHUFFLE_RANGE)) + '|' + shelfId,
                                snap->id, cursor.empty());
  // Fills a page and leaves a full lookahead behind it, so the next page usually needs no ranking of its own.
  const std::size_t chunk = static_cast<std::size_t>(FEED_VARIETY.lookahead) + limit + 1;
  // One past the page, so the last page knows it is the last and hands out no cursor to an empty one.
  const std::size_t want = offset + limit + 1;
  while (stream.served.size() < want) {
    if (!stream.exhausted && stream.diversifier.pending() < static_cast<std::size_t>(FEED_VARIETY.lookahead)) {
      if (!stream.pool) stream.pool = candidates(*snap, type, shelf ? &*shelf : nullptr);
      const auto ranked = topByKey(*stream.pool, key, false, chunk, stream.after);
      stream.exhausted = ranked.size() < chunk;
      if (!ranked.empty()) stream.after = ranked.back();
      pushRanked(stream.diversifier, *snap, ranked, BOOSTED_REASON_CAP);
    }
    const auto next = stream.diversifier.next();
    if (!next) break;
    stream.served.push_back(*next);
  }

  const std::size_t from = std::min(offset, stream.served.size()), to = std::min(offset + limit, stream.served.size());
  const std::vector<i64> page(stream.served.begin() + std::ptrdiff_t(from), stream.served.begin() + std::ptrdiff_t(to));
  return {{"items", withReasons(page, creditIn(*snap))},
          {"nextCursor", stream.served.size() > offset + limit ? Json(encodeCursor(Json::array({offset + limit, snap->id}))) : Json(nullptr)},
          // The client keeps the total of the first page.
          {"total", cursor.empty() ? Json(stream.pool ? stream.pool->size() : 0) : Json(nullptr)}};
}

// --- Shelves ----------------------------------------------------------------------------------------------

constexpr std::size_t SHELF_SIZE = 12;
/** A shelf with fewer than this many items is left off rather than shown half empty. */
constexpr std::size_t MIN_SHELF = 3;
/** Ranked candidates per shelf; the variety pass picks its row from these. */
constexpr std::size_t SHELF_CANDIDATES = 60;
constexpr DiversifyOptions SHELF_VARIETY{.window = int(SHELF_SIZE), .folderCap = 3, .reasonCap = 0, .dupDistance = FEED_VARIETY.dupDistance,
                                         .dupWindow = int(SHELF_SIZE), .lookahead = int(SHELF_CANDIDATES)};

/** Taste tags strong enough to name a "because you like" shelf: your own, unmuted, not ratings. */
std::vector<std::string> topTasteTags(const Snapshot& snap) {
  const auto ratings = db().ids("SELECT id FROM tags WHERE category = 'rating'");
  std::vector<const ProfileTag*> tags;
  for (const auto& t : *snap.profile)
    if (!t.related && t.weight > 0 && std::find(ratings.begin(), ratings.end(), t.tagId) == ratings.end()) tags.push_back(&t);
  std::stable_sort(tags.begin(), tags.end(), [](const auto* a, const auto* b) { return a->weight > b->weight; });
  std::vector<std::string> out;
  for (const auto* t : tags) out.push_back(t->name);
  return out;
}

Json discoverShelves(const Input& in) {
  const auto type = in.maybeOneOf("type", SAKUYA_MEDIA_TYPES);
  const double surprise = in.maybeNumber("surprise", {0, 1}).value_or(0.3);
  const i64 seed = in.maybeInteger("seed").value_or(1);
  // Set by the page on open. Before building: it is what moves "last visit" on to the visit before this one.
  if (in.maybeOneOf("visit", {"0", "1"}) == "1") recordVisit();
  const SnapshotPtr snap = currentSnapshot();
  const RankKey key{*snap, surprise, ShuffleKey(seed)};
  // Each item fills one slot on the page: a picture under "because you like rain" isn't repeated under "new".
  std::unordered_set<i64> used;
  Json shelves = Json::array();
  for (const auto& def : shelfDefs(topTasteTags(*snap))) {
    Diversifier variety(SHELF_VARIETY);
    pushRanked(variety, *snap, topByKey(candidates(*snap, type, &def), key, false, SHELF_CANDIDATES + used.size()), std::nullopt, used);
    const auto row = takeVaried(variety, SHELF_SIZE);
    if (row.size() < MIN_SHELF) continue;
    used.insert(row.begin(), row.end());
    Json shelf = {{"id", def.id}, {"title", def.title}, {"subtitle", def.subtitle}};
    if (!def.tag.empty()) shelf["tag"] = def.tag;
    shelf["items"] = withReasons(row, creditIn(*snap));
    shelves.push_back(std::move(shelf));
  }
  return {{"shelves", std::move(shelves)}};
}

// --- Taste panel --------------------------------------------------------------------------------------------

/** How many taste tags the panel lists, of your own and of their neighbours. */
constexpr std::size_t PANEL_TAGS = 14;
constexpr std::size_t PANEL_RELATED = 6;

Json profilePanel() {
  const auto profile = currentProfile();
  std::vector<const ProfileTag*> direct, related;
  i64 active = 0;
  for (const auto& t : *profile) {
    (t.related ? related : direct).push_back(&t);
    active += !t.related && t.weight > 0;
  }
  // By engagement alone, so a chip stays where it is while it is clicked through boost and mute.
  for (auto* list : {&direct, &related})
    std::sort(list->begin(), list->end(), [](const auto* a, const auto* b) { return a->base != b->base ? a->base > b->base : a->tagId < b->tagId; });
  const double top = direct.empty() || direct[0]->base <= 0 ? 1 : direct[0]->base;

  std::vector<std::pair<std::string, std::string>> modes;
  for (Cursor c = db().query("SELECT tag, mode FROM tag_preferences"); c.next();) modes.emplace_back(c.s(0), c.s(1));
  std::unordered_map<std::string_view, const ProfileTag*> byName;
  for (const auto& t : *profile) byName[t.name] = &t;

  std::vector<std::string> names;
  for (std::size_t i = 0; i < std::min(PANEL_TAGS, direct.size()); i++) names.push_back(direct[i]->name);
  for (std::size_t i = 0; i < std::min(PANEL_RELATED, related.size()); i++) names.push_back(related[i]->name);
  // A tag with a preference stays listed even once it falls out of the top, so that it can be taken back.
  const std::unordered_set<std::string> listed(names.begin(), names.end());
  for (const auto& [name, mode] : modes)
    if (!listed.contains(name)) names.push_back(name);

  Json tags = Json::array();
  for (const auto& name : names) {
    const auto it = byName.find(name);
    const ProfileTag* t = it == byName.end() ? nullptr : it->second;
    const auto mode = std::find_if(modes.begin(), modes.end(), [&](const auto& m) { return m.first == name; });
    Cursor info = db().query("SELECT category, display_name FROM tags WHERE name = ?", name);
    const bool exists = info.next();
    tags.push_back({{"name", name},
                    {"category", exists ? info.s(0) : "general"},
                    {"displayName", exists ? info.json(1) : Json(nullptr)},
                    {"weight", t ? std::min(t->base / top, 1.0) : 0.0},
                    {"related", t && t->related},
                    {"mode", mode == modes.end() ? Json(nullptr) : Json(mode->second)}});
  }
  return {{"tags", std::move(tags)}, {"activeTags", active}, {"hiddenCount", db().count("SELECT COUNT(*) FROM media_feedback WHERE kind = 'hidden'")}};
}

// --- More like this ------------------------------------------------------------------------------------------

struct SharedTag {
  i64 tagId;
  std::string name;
  double idf;
};

/**
 * Media sharing tags with `sourceId`, best `limit` by summed idf, hidden and muted items left out.
 *
 * Going through everything that carries any of the tags is the definition, but on a booru-tagged library a
 * few dozen of them ("solo", "simple background") sit on a large share of items. So candidates are ranked on
 * the distinctive tags and the leaders ranked again with every shared tag. The full walk still runs when too
 * few items share a distinctive tag, e.g. for a source tagged only "1girl".
 */
std::vector<i64> rankSharedTags(i64 sourceId, const std::vector<SharedTag>& tags, std::size_t limit) {
  std::vector<SharedTag> distinctive, common;
  for (const auto& t : tags) (t.idf >= std::log(LIKE_DISTINCTIVE) ? distinctive : common).push_back(t);

  // By media id: 1 for what may be listed.
  std::vector<std::uint8_t> allowed(mediaIdLimit());
  for (const auto id : allMedia()->ids()) allowed[static_cast<std::size_t>(id)] = 1;
  allowed[static_cast<std::size_t>(sourceId)] = 0;
  for (const i64 id : blockedMedia())
    if (static_cast<std::size_t>(id) < allowed.size()) allowed[static_cast<std::size_t>(id)] = 0;

  const auto walk = [&](const std::vector<SharedTag>& walked, std::size_t take) {
    std::vector<double> score(allowed.size());
    Ids found;
    for (const auto& t : walked) {
      const IdSetPtr tagged = taggedWith(t.tagId);
      for (const auto id : tagged->ids()) {
        const auto at = static_cast<std::size_t>(id);
        if (at >= allowed.size() || !allowed[at]) continue;
        if (score[at] == 0) found.push_back(id);  // every idf is above 0
        score[at] += t.idf;
      }
    }
    return topByKey(found, [&](i64 id) { return score[static_cast<std::size_t>(id)]; }, false, take);
  };
  const auto idsOf = [limit](const std::vector<Ranked>& ranked) {
    std::vector<i64> out;
    for (std::size_t i = 0; i < std::min(limit, ranked.size()); i++) out.push_back(ranked[i].id);
    return out;
  };

  if (!distinctive.empty()) {
    auto leaders = walk(distinctive, limit * LIKE_RERANK);
    if (leaders.size() >= limit) {
      if (!common.empty()) {
        std::vector<double> extra(leaders.size());
        for (const auto& t : common) {
          const IdSetPtr tagged = taggedWith(t.tagId);
          for (std::size_t i = 0; i < leaders.size(); i++)
            if (tagged->has(leaders[i].id)) extra[i] += t.idf;
        }
        for (std::size_t i = 0; i < leaders.size(); i++) leaders[i].key += extra[i];
        std::sort(leaders.begin(), leaders.end(), [](const Ranked& a, const Ranked& b) { return a.key != b.key ? a.key > b.key : a.id > b.id; });
      }
      return idsOf(leaders);
    }
  }
  return idsOf(walk(tags, limit));
}

/** The media whose picture looks most like `sourceId`'s, hidden and muted items left out. Empty when it can't be told. */
std::vector<i64> visualNeighbours(i64 sourceId, std::size_t limit) {
  std::vector<i64> out;
  if (!semanticSearchEnabled()) return out;
  const auto vec = mediaEmbedding(sourceId);
  if (!vec) return out;
  const auto blocked = blockedMedia();
  std::unordered_set<i64> skip(blocked.begin(), blocked.end());
  skip.insert(sourceId);
  for (const auto& r : topAfter(scoreAll(*vec), limit, {}, &skip)) out.push_back(r.id);
  return out;
}

/**
 * Items sharing tags with `id`, each shared tag worth log(N / usage): a tag on three items says far more
 * about a picture than one on half the library. Rating tags are left out, since sharing "general" says
 * nothing about content. With search by description on, items that look alike are mixed in.
 */
Json moreLikeThis(i64 id, std::size_t limit) {
  Json source = withReasons({id}, [](i64) { return Reason{}; });
  if (source.empty()) throw HttpError(404, "Media not found");
  const auto total = double(db().count("SELECT COUNT(*) FROM media"));
  std::vector<SharedTag> weighted;
  for (Cursor c = db().query("SELECT mt.tag_id, t.name, (SELECT COUNT(*) FROM media_tags x WHERE x.tag_id = mt.tag_id)"
                             " FROM media_tags mt JOIN tags t ON t.id = mt.tag_id WHERE mt.media_id = ? AND t.category <> 'rating'", id);
       c.next();)
    if (const double idf = std::log(total / double(std::max<i64>(c.i(2), 1))); idf > 0) weighted.push_back({c.i(0), c.s(1), idf});
  const auto visual = visualNeighbours(id, limit);

  std::vector<i64> ids;
  if (!weighted.empty()) ids = rankSharedTags(id, weighted, limit);
  if (!visual.empty()) ids = fuseRankings({{ids, 1}, {visual, 1}}, limit, LIKE_FUSE_K);

  // A card credits the rarest tag its item shares.
  std::stable_sort(weighted.begin(), weighted.end(), [](const SharedTag& a, const SharedTag& b) { return a.idf != b.idf ? a.idf > b.idf : a.tagId < b.tagId; });
  std::unordered_map<i64, std::size_t> rarity;
  for (std::size_t i = 0; i < weighted.size(); i++) rarity[weighted[i].tagId] = i;
  std::unordered_map<i64, std::size_t> rarest;
  for (Cursor c = db().query("SELECT mt.media_id, mt.tag_id FROM json_each(?) j CROSS JOIN media_tags mt ON mt.media_id = j.value", "[" + joinIds(ids) + "]"); c.next();)
    if (const auto it = rarity.find(c.i(1)); it != rarity.end()) {
      const auto [at, first] = rarest.try_emplace(c.i(0), it->second);
      if (!first) at->second = std::min(at->second, it->second);
    }
  Json items = withReasons(ids, [&](i64 media) {
    const auto it = rarest.find(media);
    return it == rarest.end() ? Reason{} : Reason{&weighted[it->second].name, false};
  });
  return {{"source", std::move(source[0])}, {"items", std::move(items)}, {"ranking", visual.empty() ? "tags" : "visual"}};
}

}  // namespace

void registerDiscoverRoutes(Router& router) {
  router.get("/api/discover", [](Request& req, Response& res) { res.json(discoverFeed(Input(req.queryObject(), true))); });
  router.get("/api/discover/shelves", [](Request& req, Response& res) { res.json(discoverShelves(Input(req.queryObject(), true))); });
  router.get("/api/discover/profile", [](Request&, Response& res) { res.json(profilePanel()); });

  router.put("/api/discover/tags/:name", [](Request& req, Response& res) {
    const Input in(req.body());
    const std::string& name = req.param("name");
    Json mode = nullptr;
    if (in.isNull("mode")) {
      db().run("DELETE FROM tag_preferences WHERE tag = ?", name);
    } else {
      mode = in.oneOf("mode", SAKUYA_DISCOVER_TAG_MODES);
      db().run("INSERT INTO tag_preferences (tag, mode, updated_at) VALUES (?, ?, ?)"
               " ON CONFLICT(tag) DO UPDATE SET mode = excluded.mode, updated_at = excluded.updated_at",
               name, mode.get<std::string>(), nowMs());
    }
    bumpTasteVersion();
    res.json({{"name", name}, {"mode", mode}});
  });

  router.post("/api/discover/feedback", [](Request& req, Response& res) {
    const Input in(req.body());
    const i64 id = in.integer("mediaId", {.min = 1});
    const bool hidden = in.boolean("hidden");
    if (!db().getInt("SELECT 1 FROM media WHERE id = ?", id)) throw HttpError(404, "Media not found");
    if (hidden) db().run("INSERT OR REPLACE INTO media_feedback (media_id, kind, at) VALUES (?, 'hidden', ?)", id, nowMs());
    else db().run("DELETE FROM media_feedback WHERE media_id = ? AND kind = 'hidden'", id);
    bumpTasteVersion();
    res.json({{"mediaId", id}, {"hidden", hidden}});
  });

  // "Show hidden items again": forgets every Not interested at once.
  router.del("/api/discover/feedback", [](Request&, Response& res) {
    const i64 cleared = db().run("DELETE FROM media_feedback WHERE kind = 'hidden'");
    bumpTasteVersion();
    res.json({{"cleared", cleared}});
  });

  router.get("/api/discover/like/:id", [](Request& req, Response& res) {
    const auto limit = Input(req.queryObject(), true).maybeInteger("limit", {1, 200}).value_or(60);
    res.json(moreLikeThis(req.id(), static_cast<std::size_t>(limit)));
  });
}

}  // namespace sakuya
