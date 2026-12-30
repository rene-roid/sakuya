#pragma once
#include <optional>
#include <string>

#include "core/http.hpp"

namespace sakuya {

void registerMediaRoutes(Router& router);       // media.cpp
void registerLibraryRoutes(Router& router);     // libraries.cpp: libraries, folders, the dashboard
void registerTagRoutes(Router& router);         // tags.cpp
void registerBoardRoutes(Router& router);       // boards.cpp: boards and saved searches
void registerSystemRoutes(Router& router);      // system.cpp: settings, storage, schedules, jobs
void registerUploadRoutes(Router& router);      // uploads.cpp
void registerTrashRoutes(Router& router);       // trash.cpp
void registerBackupRoutes(Router& router);      // backups.cpp
void registerTaggerRoutes(Router& router);      // tagger.cpp
void registerCharacterRoutes(Router& router);   // characters.cpp
void registerSemanticRoutes(Router& router);    // semantic.cpp
void registerDiscoverRoutes(Router& router);    // discover.cpp
void registerDownloaderRoutes(Router& router);  // downloader.cpp

// libraries.cpp, for the downloader
struct AttachedFolder {
  Json folder;
  bool created;
};
/** One library as the API shows it; null when there is none. */
Json libraryJson(i64 id);
/** Attach a folder to a library, or find the one already there. */
AttachedFolder attachFolder(i64 libraryId, const std::string& path);
/** Why the folder can't be attached (another library covers it), or nothing when it can. */
std::optional<std::string> sharedFolder(i64 libraryId, const std::string& path);

}  // namespace sakuya
