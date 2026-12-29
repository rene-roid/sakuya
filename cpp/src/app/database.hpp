#pragma once
#include <string>

#include "core/db.hpp"

namespace sakuya {

/** The application's database. Hold the app lock. */
Db& db();

/** Opens it, creating or upgrading it as needed. */
void openDatabase(const std::string& path);

/**
 * Settle what the previous server left unfinished. Called once this one holds the port: a second copy
 * started by accident would otherwise mark the running one's jobs as failed.
 */
void resetInterrupted();

/**
 * What free-text search sees of a media row's location, as SQL: the path from the library folder's own
 * name down, or just the name for an upload. The folders above say nothing about the picture, and with
 * them a search for your user name matched everything. `row` is "NEW" or a table alias.
 */
std::string searchPathSql(const std::string& row);

/** Media with any engagement, in the words of the partial index that lists it. */
#define SAKUYA_ENGAGED "liked = 1 OR view_count > 0 OR watched_seconds > 0 OR dwell_seconds > 0"

extern const char* const MEDIA_TAGS_COLUMN_SQL;
extern const char* const TABLES_SQL;
extern const char* const SEARCH_SQL;

}  // namespace sakuya
