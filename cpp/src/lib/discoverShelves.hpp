#pragma once
#include <optional>
#include <string>
#include <vector>

#include "core/db.hpp"

namespace sakuya {

/**
 * A shelf is a filter over the Discover feed. The shelf row and its "See all" page are the same feed with
 * this filter added, so they rank and leave out the same.
 */
struct ShelfDef {
  std::string id;
  std::string title;
  std::string subtitle;
  /** The tag's name, for a "because you like" shelf. */
  std::string tag;
  enum From {
    /** The items of `tagId`. */
    Tag,
    /** Media that meet `where`. */
    Where,
    /** What the profile credits to a neighbour of a taste tag. */
    Related,
  } from = Where;
  i64 tagId = 0;
  std::string where;
  Values params;
  /** Leaves out anything liked or opened. */
  bool unseen = false;
};

/** Every shelf, in page order. `tagNames` are the strongest taste tags, strongest first. */
std::vector<ShelfDef> shelfDefs(const std::vector<std::string>& tagNames);
/** The shelf behind a "See all" link, or nothing for an id that names none. */
std::optional<ShelfDef> shelfById(const std::string& id);

/**
 * Notes a Discover page open. "Last visit" is when the previous visit ended, so a reload or a quick trip to
 * another page doesn't empty the "new" shelf; only a return after a break moves it.
 */
void recordVisit();

/** What a tag is called on screen: `displayName`, else its name made readable. Same as tagLabelText in packages/shared. */
std::string tagLabelText(const std::string& name, const std::string& category, const std::optional<std::string>& displayName);

}  // namespace sakuya
