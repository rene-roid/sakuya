#pragma once
#include <string>
#include <vector>

#include "core/db.hpp"

namespace sakuya {

/** Point every stored path under `from` at the same place under `to`. Returns how many changed. */
int relocatePaths(Db& db, const std::string& from, const std::string& to);
/** Repair a library whose data folder was moved by hand, without its stored paths. */
void relocateMovedUploads(Db& db, const std::string& dataDir);
/** Set the log of a database that a restored backup replaced aside. Call before opening the database. */
void dropForeignLog(const std::string& dbPath);
/** Delete what a data folder move that was cut short left next to `dirs`. */
void clearMoveLeftovers(const std::vector<std::string>& dirs);
/** Copy a whole data folder to a new place, then delete the original. Close the database first. */
void migrateDataDir(const std::string& from, const std::string& to);

}  // namespace sakuya
