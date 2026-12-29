#pragma once
// Interfaces of the services that work on files: thumbnails, sprites, transcodes, the scanner, the trash.
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "app/jobs.hpp"
#include "core/json.hpp"
#include "core/util.hpp"
#include "lib/media.hpp"

namespace sakuya {

// --- ffmpeg.cpp ---------------------------------------------------------------------------------------
/** The program to run; "ffmpeg" / "ffprobe" when none was found, so that the error names it. */
const std::string& ffmpegPath();
const std::string& ffprobePath();
/**
 * Goes in front of every file ffmpeg or ffprobe reads. A download can be a playlist under a video's name,
 * and ffmpeg would open the addresses in it from inside your network.
 */
const std::vector<std::string>& localOnly();

// --- thumbnailer.cpp ----------------------------------------------------------------------------------
std::string thumbPathFor(i64 mediaId);
/** Makes and stores the thumbnail. Lets go of the lock while it works; one at a time per item. */
void generateThumbnail(const std::string& sourcePath, i64 mediaId, const std::string& type, std::optional<double> durationSeconds);
/** The perceptual hash of a picture. */
std::string imageHash(const std::string& sourcePath, i64 mediaId);
void enqueueBulkThumbnailRegenerate();
Json enqueueThumbnailRegenerate(const std::vector<i64>& mediaIds, std::optional<i64> libraryId = {});

// --- transcoder.cpp -----------------------------------------------------------------------------------
std::string transcodePathFor(i64 mediaId);
/** The transcode when there is one, else the file itself. */
std::string playablePathFor(i64 mediaId, const std::string& sourcePath);
void clearStaleTranscodes();
std::string runTranscodeJob(JobHandle& job, const std::vector<i64>& mediaIds);
Json enqueueTranscodeJob(const std::vector<i64>& mediaIds, const std::string& label);
void enqueueBulkTranscodeCheck();

// --- videoSprite.cpp ----------------------------------------------------------------------------------
constexpr int SPRITE_FRAMES = 10;
std::string spritePathFor(i64 mediaId);
bool hasCurrentSprite(i64 mediaId, const std::string& sourcePath);
void removeSprite(i64 mediaId);
/** False when no sprite could be made. */
bool generateSprite(const MediaRow& row);
std::string runSpriteJob(JobHandle& job, const std::vector<i64>& mediaIds);
void enqueueSpriteCatchUp(i64 libraryId);

// --- videoFrames.cpp ----------------------------------------------------------------------------------
void clearStaleFrames();
/**
 * Extract one frame per time into a fresh folder, hand their paths to `use`, then delete it. A time ffmpeg
 * can't decode is skipped, so `use` can get fewer paths than times, or none.
 */
void withVideoFrames(const std::string& sourcePath, const std::vector<double>& times,
                     const std::function<void(const std::vector<std::string>& frames)>& use);

// --- scanner.cpp --------------------------------------------------------------------------------------
Json enqueueScanJob(i64 libraryId);
Json enqueueGifReclassifyJob(bool toVideo);
/** "image", "video" or "" for a lowercase extension with its dot. */
std::string mediaTypeForExt(const std::string& ext);
/** A .ts file can also be TypeScript. */
bool isTransportStream(const std::string& filePath);
/**
 * Add or refresh one file; `source` is "folder" or "upload". Returns the id of a new or changed item, or
 * nothing when the file is unchanged, gone or not media.
 */
std::optional<i64> indexFile(const std::string& filePath, i64 libraryId, const std::string& source, i64 createdAt = nowMs());

// --- sidecar.cpp --------------------------------------------------------------------------------------
/** The gallery-dl JSON next to a file, or nothing. */
std::optional<std::string> sidecarOnDisk(const std::string& file);
/** Apply a sidecar to the media row of `file`. True when it did. `touched` collects tags to recount. */
bool syncSidecar(const std::string& file, const std::string& sidecar, std::unordered_set<i64>& touched);

// --- mediaRemoval.cpp ---------------------------------------------------------------------------------
/**
 * Remove media rows and everything made from them; the source file is up to the caller. In steps that let
 * requests in between. `alongside` runs inside each step's transaction with the ids it removes.
 */
void removeMediaRows(const std::vector<i64>& ids, const std::function<void(const std::vector<i64>&)>& alongside = nullptr);

// --- trash.cpp ----------------------------------------------------------------------------------------
struct TrashOutcome {
  std::vector<i64> removed;
  /** `{ id, error }` for each that stayed. */
  Json failed = Json::array();
};
TrashOutcome trashMedia(const std::vector<MediaRow>& rows);
/** Finish moves a killed server left half done. */
void finishInterrupted();
void startTrashPurge();

// --- jobScheduler.cpp ---------------------------------------------------------------------------------
/** `{ mode, intervalMinutes }` in effect for a library, or for all with none given. */
Json resolveSchedule(const std::string& jobType, std::optional<i64> libraryId);
void dispatchAfterScan(i64 libraryId);
/** Queue the catch-up of "embeddings" or "characters" over every library. Null when nothing is left to do. */
Json catchUpEveryLibrary(const std::string& jobType);
/** Returns how many jobs were started. */
int runAllNow(std::optional<i64> libraryId, const std::optional<std::string>& jobType);
void startScheduler();

// --- cleanup.cpp, backup.cpp --------------------------------------------------------------------------
Json performCleanup();
Json enqueueCleanupJob();
Json enqueueBackupJob();

}  // namespace sakuya
