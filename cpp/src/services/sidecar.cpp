#include <algorithm>

#include "app/database.hpp"
#include "core/lock.hpp"
#include "core/unicode.hpp"
#include "core/url.hpp"
#include "services/media_files.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

constexpr std::size_t MAX_TAGS = 300;
constexpr std::size_t MAX_TAG_LENGTH = 120;

const Json& field(const Json& data, const char* key) {
  static const Json NOTHING;
  if (!data.is_object()) return NOTHING;
  const auto it = data.find(key);
  return it == data.end() ? NOTHING : *it;
}

/** Trimmed text, or "" for anything else. */
std::string text(const Json& value) { return value.is_string() ? trim(value.get_ref<const std::string&>()) : ""; }

/** Booru tag strings are separated by spaces; lists have one tag per entry, or `{ name }` objects. */
std::vector<std::string> tagList(const Json& value) {
  if (value.is_string()) return split(collapseSpace(value.get_ref<const std::string&>(), " "), ' ');
  std::vector<std::string> out;
  if (value.is_array())
    for (const auto& item : value) {
      const Json& name = item.is_object() ? field(item, "name") : item;
      if (name.is_string()) out.push_back(name.get<std::string>());
    }
  return out;
}

std::optional<std::string> link(const Json& value) {
  const std::string raw = text(value);
  return raw.empty() || jsLength(raw) > 2048 ? std::nullopt : httpUrl(raw);
}

/** Post pages of sites whose metadata carries an id but no address. */
std::optional<std::string> postUrl(const std::string& site, const Json& data) {
  static const std::unordered_map<std::string, std::string> PAGES = {
      {"danbooru", "https://danbooru.donmai.us/posts/"},
      {"e621", "https://e621.net/posts/"},
      {"gelbooru", "https://gelbooru.com/index.php?page=post&s=view&id="},
      {"safebooru", "https://safebooru.org/index.php?page=post&s=view&id="},
      {"yandere", "https://yande.re/post/show/"},
      {"konachan", "https://konachan.com/post/show/"},
      {"pixiv", "https://www.pixiv.net/artworks/"}};
  const auto idOf = [&](const char* key) {
    const Json& id = field(data, key);
    return id.is_string() ? id.get<std::string>() : id.is_number() ? dump(id) : "";
  };
  if (site == "twitter") {
    const std::string author = text(field(field(data, "author"), "name")), id = idOf("tweet_id");
    if (author.empty() || id.empty()) return std::nullopt;
    return httpUrl("https://x.com/" + author + "/status/" + id);
  }
  const auto page = PAGES.find(site);
  const std::string id = idOf("id");
  return page == PAGES.end() || id.empty() ? std::nullopt : httpUrl(page->second + id);
}

std::optional<std::string> sourceUrlOf(const Json& data) {
  for (const char* key : {"post_url", "page_url", "descriptionurl", "webpage_url"})
    if (auto url = link(field(data, key))) return url;
  if (auto url = postUrl(text(field(data, "category")), data)) return url;
  // A booru's own `source` is where the art was first posted, the next best place to go.
  return link(field(data, "source"));
}

/** gallery-dl's default is the whole name plus ".json"; a converted ugoira's keeps the name of its zip, and a
 * custom format may drop the media extension. */
std::vector<std::string> sidecarNames(const std::string& file) {
  const std::string stem = file.substr(0, file.size() - extname(file).size());
  return {file + ".json", stem + ".zip.json", stem + ".json"};
}

/**
 * Replace an item's sidecar tags with these, without the vetoed ones, and note its address. The caller counts
 * the `touched` tags once for a whole scan: a recount per item was most of the time a big one took.
 */
void applySidecar(i64 mediaId, const SidecarMetadata& meta, i64 mtime, std::unordered_set<i64>& touched) {
  std::unordered_set<i64> vetoed;
  for (const i64 id : db().ids("SELECT tag_id FROM media_tag_vetoes WHERE media_id = ?", mediaId)) vetoed.insert(id);
  rewritingLinks(mediaId, [&] {
    for (const auto& [_, tagId] : releaseLinks(TagSource::Meta, "media_id = ?", {mediaId})) touched.insert(tagId);
    for (const auto& tag : meta.tags) {
      const i64 tagId = upsertTag(tag.name, tag.category);
      // Tags are shared, so a name first seen in a list without categories stays 'general' until a site that
      // has them says otherwise.
      if (tag.category != "general") db().run("UPDATE tags SET category = ? WHERE id = ? AND category = 'general'", tag.category, tagId);
      if (vetoed.contains(tagId)) continue;
      linkTag(mediaId, tagId, TagSource::Meta);
      touched.insert(tagId);
    }
    for (const i64 tagId : recomputeImplied({mediaId})) touched.insert(tagId);
    db().run("UPDATE media SET source_url = ?, sidecar_mtime = ? WHERE id = ?", meta.sourceUrl, mtime, mediaId);
  });
}

}  // namespace

/*
 * Fields differ per site; the ones read are:
 *
 * - danbooru `tag_string_{artist,copyright,character,general}` and gelbooru/moebooru
 *   `tags_{artist,copyright,character,general}`, text or lists;
 * - e621 `tags: { artist: [], copyright: [], character: [], general: [], species: [] }`;
 * - an `artist` text or list, pixiv `user.name`, and twitter/deviantart `author.name|username`;
 * - a plain `tags` list or text, and danbooru's `tag_string` without categories, as general tags;
 * - `post_url`, `page_url`, `descriptionurl` (Wikimedia) or the site's own post page, else the booru
 *   `source` field, as the address.
 *
 * Ratings and booru meta tags (`highres`, `translated`…) are skipped: the tagger already rates every image,
 * and meta tags describe the upload rather than the picture.
 */
std::optional<SidecarMetadata> parseSidecar(const Json& data) {
  if (!data.is_object()) return std::nullopt;
  SidecarMetadata out;
  std::unordered_set<std::string> seen;
  const auto add = [&](const std::vector<std::string>& names, const char* category) {
    for (const auto& raw : names) {
      const std::string name = normalizeTagName(raw);
      if (name.empty() || jsLength(name) > MAX_TAG_LENGTH || seen.contains(name)) continue;
      bool bad = false;
      eachChar(name, [&](char32_t c, std::string_view) { bad |= c == ',' || c < 32 || (c >= 127 && c < 160); });
      if (bad) continue;
      if (seen.size() >= MAX_TAGS) return;
      seen.insert(name);
      out.tags.push_back({name, category});
    }
  };

  const Json& tags = field(data, "tags");
  const Json& artist = field(data, "artist");
  // Text here is one name ("David Revoy"), not several tags with spaces between them.
  add(tagList(field(data, "tag_string_artist")), "artist");
  add(tagList(field(data, "tags_artist")), "artist");
  add(tagList(field(tags, "artist")), "artist");
  add(artist.is_string() ? std::vector{artist.get<std::string>()} : tagList(artist), "artist");
  for (const std::string category : {"copyright", "character", "general"}) {
    add(tagList(field(data, ("tag_string_" + category).c_str())), category.c_str());
    add(tagList(field(data, ("tags_" + category).c_str())), category.c_str());
    add(tagList(field(tags, category.c_str())), category.c_str());
  }
  add(tagList(field(tags, "species")), "general");

  if (std::none_of(out.tags.begin(), out.tags.end(), [](const auto& tag) { return tag.category == "artist"; })) {
    // `author` first: on twitter `user` is whose timeline was downloaded, not who posted the tweet.
    const Json& author = field(data, "author");
    for (const std::string& name : {text(field(author, "name")), text(field(author, "username")), text(field(field(data, "user"), "name"))})
      if (!name.empty()) {
        add({name}, "artist");
        break;
      }
  }
  if (!tags.is_object()) add(tagList(tags), "general");
  const Json& general = field(data, "tag_string_general");
  if (general.is_null() || general == "" || general == false || general == 0) add(tagList(field(data, "tag_string")), "general");
  out.sourceUrl = sourceUrlOf(data);
  return out;
}

std::optional<std::string> sidecarFor(const std::string& file, const std::unordered_set<std::string>& jsonFiles) {
  if (jsonFiles.empty()) return std::nullopt;
  for (auto& name : sidecarNames(file))
    if (jsonFiles.contains(name)) return name;
  return std::nullopt;
}

std::optional<std::string> sidecarOnDisk(const std::string& file) {
  for (auto& name : sidecarNames(file))
    if (exists(name)) return name;
  return std::nullopt;
}

bool syncSidecar(const std::string& file, const std::string& sidecar, std::unordered_set<i64>& touched) {
  struct Row {
    i64 id;
    std::optional<i64> mtime;
  };
  const auto find = [&]() -> std::optional<Row> {
    auto c = db().query("SELECT id, sidecar_mtime FROM media WHERE path = ?", file);
    return c.next() ? std::optional(Row{c.i(0), c.oi(1)}) : std::nullopt;
  };
  const auto row = find();
  if (!row) return true;
  i64 mtime = 0;
  std::optional<SidecarMetadata> meta;
  {
    Unlocked reading;
    const auto stat = statFile(sidecar);
    if (!stat) return true;
    mtime = stat->roundedMtime();
    if (row->mtime == mtime) return true;
    try {
      meta = parseSidecar(Json::parse(validUtf8(readFile(sidecar))));
    } catch (const std::exception& err) {
      logError("unreadable metadata sidecar " + sidecar + ": " + err.what());
    }
  }
  // The item may have been deleted while the file was read; links to it would stay behind for good.
  const auto now = find();
  if (!now || now->id != row->id) return true;
  if (!meta) {
    // Noted all the same, so a broken file isn't read again on every scan.
    db().run("UPDATE media SET sidecar_mtime = ? WHERE id = ?", mtime, row->id);
    return false;
  }
  applySidecar(row->id, *meta, mtime, touched);
  return true;
}

}  // namespace sakuya
