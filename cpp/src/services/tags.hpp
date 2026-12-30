#pragma once
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"

namespace sakuya {

/**
 * Tags, the links from media to them, and the two relations between them: a sibling is an old name merged
 * into another tag, an implication puts a second tag wherever the first one is.
 */

/** Where a link came from. How firmly each holds is in tags.cpp; `rankOf`. */
enum class TagSource { User, Meta, Character, Ai, Implied };
const char* sourceName(TagSource source);

/** The tag's id, creating it with `category` if it doesn't exist. Siblings are not followed. */
i64 ensureTag(const std::string& name, const std::string& category);
/** The id a link to `name` is written under: the tag itself, or the tag it was merged into. */
i64 upsertTag(const std::string& name, const std::string& category);
std::optional<i64> findTag(const std::string& name);
/** The tag a write of `tagId` lands on: what it was merged into, else itself. */
i64 resolveSibling(i64 tagId);
/** Names with every merged one swapped for its target, without repeats. */
std::vector<std::string> canonicalTagNames(const std::vector<std::string>& names);
/** What `name` was merged into, or nothing when it wasn't. */
std::optional<std::string> siblingTargetName(const std::string& name);

/**
 * Put a tag on an item, or take over a link of a weaker source. Only the user writes past a veto; code that
 * adds by hand clears it.
 */
void linkTag(i64 mediaId, i64 tagId, TagSource source, std::optional<double> confidence = {});
/**
 * Take a tag off one item by hand. When something else put it there (the AI, a sidecar, an implication) a
 * veto is recorded, so that source leaves it off from now on.
 */
void unlinkTag(i64 mediaId, i64 tagId);
void clearVeto(i64 mediaId, i64 tagId);
/**
 * Take the `source` links (Meta or Character) matching `where` off. One that still carries the AI's score
 * goes back to the AI rather than away. Returns the (media, tag) pairs that changed.
 */
std::vector<std::pair<i64, i64>> releaseLinks(TagSource source, const std::string& where, const std::vector<i64>& params);

/**
 * Run `write`, which changes many of one item's links, in a transaction that touches the item's row in the
 * search index once. Every write to media_tags rewrites that whole row through a trigger.
 */
void rewritingLinks(i64 mediaId, const std::function<void()>& write);

/** Count again how many items carry each tag, and tell the caches built from links that they changed. */
void refreshUsageCounts(const std::vector<i64>& tagIds);
/** Only the counting, for a job that tells the caches less often. */
void recountTags(const std::vector<i64>& tagIds);
void noteLinksChanged();
/** When the caches were last told, in milliseconds. */
i64 linksChangedAt();
/** Moves whenever a media gains or loses a tag. */
i64 tagLinksVersion();

/**
 * Bring the implied links of these media in line with the implications and their other tags. Returns the
 * tags whose links changed, for refreshUsageCounts. `force` runs it even with no implication left, which is
 * how removing the last one clears what it added.
 */
std::vector<i64> recomputeImplied(const std::vector<i64>& mediaIds, bool force = false);
/** Whether the item's other tags imply `tagId`. */
bool impliedOn(i64 mediaId, i64 tagId);

/** What a change of relations touched. */
struct RelationChange {
  std::vector<i64> touchedTags;
  /** Media whose implied tags need a recompute. */
  std::vector<i64> mediaIds;
  bool force = false;
};
RelationChange addSibling(const std::string& from, const std::string& to, const std::string& category);
void removeSibling(const std::string& from);
RelationChange addImplication(const std::string& name, const std::string& implies, const std::string& category);
RelationChange removeImplication(const std::string& name, const std::string& implies);
/** `{ siblings, implications }` */
Json listRelations();

/** Once, after opening the database. */
void initTags();

}  // namespace sakuya
