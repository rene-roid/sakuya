#pragma once
// Interfaces of the downloader (gallery-dl) and its console.
#include <optional>
#include <string>
#include <vector>

#include "core/events.hpp"
#include "core/json.hpp"
#include "core/util.hpp"

namespace sakuya {

// --- downloader.cpp -----------------------------------------------------------------------------------
/** Every change to a download item, as the API shows it. */
Events<Json>& downloadItemEvents();
/** A new batch with its items; a line an item printed; `{ id, batchId }` of an item that was removed. */
Events<Json>& downloadBatchEvents();
Events<Json>& downloadLogEvents();
Events<Json>& downloadRemovedEvents();

struct NewDownloads {
  i64 libraryId;
  std::string folderPath;
  std::vector<std::string> urls;
  /** More arguments for gallery-dl, as typed. */
  std::optional<std::string> extraArgs = {};
  std::optional<i64> cookieFileId = {};
};
/** Queues one item per address; the batch as the API shows it. */
Json enqueueDownloads(const NewDownloads& batch);
/** Newest first, each with its items. */
Json listDownloads();
Json downloadLogs(i64 itemId, i64 afterId = 0);

// A 404 when there is no such item. What doesn't fit the item's state does nothing.
void pauseDownload(i64 id);
void resumeDownload(i64 id);
void redoDownload(i64 id);
void skipDownload(i64 id);
/** `{ deleted, failed }`: files moved to the trash, and indexed files that could not be and stay where they are. */
Json removeDownload(i64 id, bool deleteFiles);

/** The library with a folder that is, or holds, `path`. */
std::optional<i64> libraryForPath(const std::string& path);
/** Put the queue left by the last run back to work. */
void resumeDownloads();

/**
 * Splits into words the way a shell does: white space separates them, single or double quotes group, and
 * quoted parts join the text around them. No escapes. An unclosed quote runs to the end.
 */
std::vector<std::string> parseShellArgs(std::string_view input);

// --- galleryDl.cpp ------------------------------------------------------------------------------------
struct GalleryDl {
  /** Null when it isn't installed. */
  std::optional<std::string> path;
  std::optional<std::string> version;
};
/** Finds one that runs: the remembered one, ours, then PATH. Lets go of the lock while it looks. */
GalleryDl detectGalleryDl();
/** The job that downloads it. */
Json installGalleryDl();

// --- consoleSession.cpp -------------------------------------------------------------------------------
/** What the program prints, as it comes; and every change of `consoleStatus`. */
Events<std::string>& consoleDataEvents();
Events<Json>& consoleStatusEvents();
/** `{ running, pid, command, startedAt }` */
Json consoleStatus();
/** The end of what the last session printed. */
const std::string& consoleBuffer();
/** Runs gallery-dl with what was typed. A 409 while one is running. */
void startConsole(const std::string& command);
void writeConsole(const std::string& text);
void stopConsole();

}  // namespace sakuya
