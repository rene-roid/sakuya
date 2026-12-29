#pragma once
// Interfaces of the services that work on files: thumbnails, sprites, transcodes, the scanner, the trash.
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/jobs.hpp"
#include "core/json.hpp"
#include "core/paths.hpp"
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
std::vector<double> spriteFrameTimes(double durationSeconds, int frames = SPRITE_FRAMES);
/** False when no sprite could be made. */
bool generateSprite(const MediaRow& row);
std::string runSpriteJob(JobHandle& job, const std::vector<i64>& mediaIds);
void enqueueSpriteCatchUp(i64 libraryId);

// --- videoFrames.cpp ----------------------------------------------------------------------------------
/**
 * Where to grab `count` frames from a video: evenly spaced, each in the middle of its share, skipping the
 * first and last second when the video is long enough to spare them. Short videos get fewer frames; an
 * unknown duration gets none.
 */
std::vector<double> frameTimes(std::optional<double> durationSeconds, int count);
struct FrameSignature {
  std::string hash;
  /** Mean red, green and blue, 0-255. */
  std::vector<double> mean;
};
/** Lets go of the lock while it reads the picture. */
FrameSignature frameSignature(const std::string& imagePath);
/**
 * Indexes of the frames worth running a model on: each one unless it looks like one already kept. A still
 * or single-scene video would otherwise pay five inferences for one picture's tags.
 */
std::vector<std::size_t> distinctFrames(const std::vector<FrameSignature>& signatures);
void clearStaleFrames();
/**
 * Extract one frame per time into a fresh folder, hand their paths to `use`, then delete it. A time ffmpeg
 * can't decode is skipped, so `use` can get fewer paths than times, or none.
 */
void withVideoFrames(const std::string& sourcePath, const std::vector<double>& times,
                     const std::function<void(const std::vector<std::string>& frames)>& use);

// --- ugoira.cpp ---------------------------------------------------------------------------------------
/**
 * Turns a pixiv ugoira zip (the frames gallery-dl leaves behind without --ugoira) into an animated gif in
 * its place. Returns the gif, or nothing when `zipPath` isn't one, the gif exists already, or it failed.
 */
std::optional<std::string> tryConvertUgoiraZip(const std::string& zipPath);

// --- unmounted.cpp ------------------------------------------------------------------------------------
/** The file system a folder is on, or nothing when it can't be read. A drive that isn't mounted changes it. */
std::optional<u64> deviceOf(const std::string& dir);
/** Devices of folders already asked about, for a caller with many files. Safe from several threads. */
class FolderDevices {
 public:
  /** `fileDevice` is what a file in `dir` says: as long as that is the same, so is the folder. */
  std::optional<u64> of(const std::string& dir, u64 fileDevice);

 private:
  struct Known {
    u64 file, folder;
  };
  std::mutex mutex_;
  std::unordered_map<std::string, Known> known_;
};
/**
 * Names the file a row stands for as '<device>:<inode>'. The device is its folder's: some layered file
 * systems report another one for the files in it, and a missing file has only a folder to ask.
 */
std::optional<std::string> fileIdOf(const std::string& file, const FileStat& stat, FolderDevices* folders = nullptr);
/** The device part of a `fileIdOf`; nothing for a row no scan has seen since the id was added. */
std::optional<u64> deviceIn(const std::optional<std::string>& fileId);
/** The closest folder above a missing file that is still there, or nothing when even the root is gone. */
std::optional<std::string> nearestFolder(const std::string& file, const std::string& rootPath);
/** Whether a drive is mounted at `dir` or above it, over the device a file there was on. */
bool hiddenUnderMount(const std::string& dir, std::optional<u64> device);
/** For `unmountedFolder`: when each empty folder last changed; nothing for one that isn't empty. */
using EmptyFolders = std::unordered_map<std::string, std::optional<i64>>;
/**
 * The empty folder a missing file seems to have been mounted over, or nothing when it was simply deleted or
 * moved. An unmounted drive leaves its mount point behind, empty and last changed before the file was ever
 * indexed there. Taking files out of a real folder changes that folder's time instead.
 */
std::optional<std::string> unmountedFolder(const std::string& file, std::optional<i64> indexedAt, const std::string& rootPath,
                                           EmptyFolders* seen = nullptr);

// --- scanner.cpp --------------------------------------------------------------------------------------
struct ProbeResult {
  std::optional<i64> width, height;
  std::optional<double> durationSeconds;
  std::string videoCodec, audioCodec;
};
/** What ffprobe says about a file. Throws when it can't read it. */
ProbeResult probeVideo(const std::string& filePath);
Json enqueueScanJob(i64 libraryId);
Json enqueueGifReclassifyJob(bool toVideo);
/** "image", "video" or "" for an extension with its dot, in any case. */
std::string mediaTypeForExt(const std::string& ext);
/** A .ts file can also be TypeScript. */
bool isTransportStream(const std::string& filePath);
/**
 * Add or refresh one file; `source` is "folder" or "upload". Returns the id of a new or changed item, or
 * nothing when the file is unchanged, gone or not media.
 */
std::optional<i64> indexFile(const std::string& filePath, i64 libraryId, const std::string& source, i64 createdAt = nowMs());

// --- sidecar.cpp --------------------------------------------------------------------------------------
struct SidecarMetadata {
  struct Tag {
    std::string name, category;
  };
  std::vector<Tag> tags;
  std::optional<std::string> sourceUrl;
};
/** The tags and post address in one gallery-dl `--write-metadata` file. Nothing for what isn't an object. */
std::optional<SidecarMetadata> parseSidecar(const Json& data);
/** The sidecar of `file` among `jsonFiles`, the .json files a scan found. */
std::optional<std::string> sidecarFor(const std::string& file, const std::unordered_set<std::string>& jsonFiles);
/** The gallery-dl JSON next to a file, or nothing. */
std::optional<std::string> sidecarOnDisk(const std::string& file);
/**
 * Apply a sidecar to the media row of `file`, unless it was already read at this date. False when it can't be
 * read or isn't JSON. `touched` collects tags to recount.
 */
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
/**
 * Delete media by moving each file into the trash and dropping its row. A file that is already gone from disk
 * just loses its row. One that can't be moved or reached keeps it and is reported as failed, rather than
 * vanishing from the library while it stays on disk.
 */
TrashOutcome trashMedia(const std::vector<MediaRow>& rows, i64 now = nowMs());
constexpr int TRASH_RETENTION_DAYS = 30;
std::string trashDir();
Json listTrash();
/** Back to its original place, or beside it under a "(restored)" name. A 404, 409 or 410 when it can't be. */
Json restoreFromTrash(i64 id);
Json deleteFromTrash(i64 id);
/** Everything in the trash, with folders no row points at, left by a crash or a restored backup. */
Json emptyTrash();
/** Entries trashed more than 30 days before `now`. Returns `{ ok, removed, freedBytes }`, as the two above. */
Json purgeTrash(i64 now = nowMs());
std::optional<std::string> trashThumbPath(i64 id);
/** The steps of `moveFile`, for tests that cut one short. */
struct FileMoves {
  std::function<bool(const std::string& from, const std::string& to)> rename = tryRename;
  std::function<void(const std::string& from, const std::string& to)> copy = copyFile;
  std::function<void(const std::string& path)> remove = removeFile;
};
FileMoves& fileMoves();
/**
 * A rename, or a copy and then a delete when the two paths are on different drives, the usual case for a
 * library on another one. The copy keeps the date, so a rescan of a restored file doesn't take it for a
 * changed one. It takes its final name once it is whole and on the disk, and only then does the original go.
 */
void moveFile(const std::string& from, const std::string& to);
/** Finish moves a killed server left half done. */
void finishInterrupted();
void startTrashPurge();

// --- jobScheduler.cpp ---------------------------------------------------------------------------------
/** `{ mode, intervalMinutes }` in effect for a library, or for all with none given. */
Json resolveSchedule(const std::string& jobType, std::optional<i64> libraryId);
/** Queue the follow-ups set to run after a scan. */
void dispatchAfterScan(i64 libraryId);
/** Start a scheduled job when its last run, or attempt, is a full interval old. */
bool checkSchedule(const std::string& jobType, std::optional<i64> libraryId, i64 now = nowMs());
/** Queue the catch-up of "embeddings" or "characters" over every library. Null when nothing is left to do. */
Json catchUpEveryLibrary(const std::string& jobType);
/** Returns how many jobs were started. */
int runAllNow(std::optional<i64> libraryId, const std::optional<std::string>& jobType);
void startScheduler();

// --- cleanup.cpp, backup.cpp --------------------------------------------------------------------------
/** Orphan files, tag counts, old history and old trash. */
Json performCleanup(i64 now = nowMs());
Json enqueueCleanupJob();
std::string backupsDir();
/** `{ name, sizeBytes, createdAt }`, newest first. */
Json listBackups();
/** Writes a copy of the database, then keeps the newest `backup_keep`. Returns its path. */
std::string runBackup(i64 now = nowMs());
Json enqueueBackupJob();

}  // namespace sakuya
