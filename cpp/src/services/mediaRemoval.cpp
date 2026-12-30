#include "app/database.hpp"
#include "core/lock.hpp"
#include "services/media_files.hpp"
#include "services/models.hpp"
#include "services/tags.hpp"

namespace sakuya {

/** Each row costs a search-index delete and one per tag link; 100 keep a step well under 100 ms. */
static constexpr std::size_t STEP = 100;

/**
 * What goes with a row: tag links, board memberships, vetoes and detections (by foreign key), the search
 * index row (by trigger), a library cover pointing at it, and the thumbnail, sprite, transcode and character
 * crops on disk. The file itself is up to the caller: a pruned one is already gone, and a folder that is
 * detached keeps its files.
 */
void removeMediaRows(const std::vector<i64>& ids, const std::function<void(const std::vector<i64>&)>& alongside) {
  std::unordered_set<i64> touched;
  std::exception_ptr failed;
  try {
    for (const auto& part : chunked(ids, STEP)) {
      const std::string in = placeholders(part.size());
      db().transaction([&] {
        if (alongside) alongside(part);
        for (const i64 tag : db().ids("SELECT DISTINCT tag_id FROM media_tags WHERE media_id IN (" + in + ")", part)) touched.insert(tag);
        // Media before their links: deleting a link rewrites the item's row in the search index, once per
        // link, unless the item is already gone.
        db().run("DELETE FROM media WHERE id IN (" + in + ")", part);
        db().run("DELETE FROM media_tags WHERE media_id IN (" + in + ")", part);
        db().run("UPDATE libraries SET thumbnail_media_id = NULL WHERE thumbnail_media_id IN (" + in + ")", part);
      });
      std::vector<std::string> files;
      for (const i64 id : part)
        for (auto& file : {thumbPathFor(id), transcodePathFor(id), characterCropDirFor(id), spritePathFor(id)}) files.push_back(file);
      Unlocked others;
      for (const auto& file : files) removeAll(file);
    }
  } catch (...) {
    failed = std::current_exception();
  }
  if (!touched.empty()) {
    // A big library's tags are thousands, each counted over all its links.
    for (const auto& part : chunked(std::vector<i64>(touched.begin(), touched.end()), ID_CHUNK)) {
      recountTags(part);
      yieldLock();
    }
    noteLinksChanged();
  }
  if (failed) std::rethrow_exception(failed);
}

}  // namespace sakuya
