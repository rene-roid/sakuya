#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sakuya {

/**
 * Paths are UTF-8 strings everywhere, on Windows too, because that is what the database and the API
 * hold. `P` and `S` convert at the edge to the file system library.
 */
std::filesystem::path P(std::string_view path);
std::string S(const std::filesystem::path& path);

#ifdef _WIN32
constexpr char SEP = '\\';
/** Between the folders of the PATH variable. */
constexpr char PATH_LIST_SEP = ';';
#else
constexpr char SEP = '/';
constexpr char PATH_LIST_SEP = ':';
#endif

// Node's `path` module. All of these only look at the text.
std::string dirname(std::string_view path);
std::string basename(std::string_view path);
/** With the dot: ".jpg"; "" for none, and for a name that only starts with a dot. */
std::string extname(std::string_view path);
/** Lowercased. */
std::string lowerExt(std::string_view path);
std::string joinPath(std::string_view a, std::string_view b);
template <class... Rest>
std::string joinPath(std::string_view a, std::string_view b, Rest... rest) {
  return joinPath(joinPath(a, b), rest...);
}
bool isAbsolute(std::string_view path);
/** Absolute and without "." or ".." or a trailing separator, relative to `base` (default: the working directory). */
std::string resolvePath(std::string_view path, std::string_view base = {});

/** True when `child` is `root` or lives beneath it. Both absolute. */
bool isUnder(std::string_view child, std::string_view root);

// File system calls that answer instead of throwing.
bool exists(const std::string& path);
bool isDirectory(const std::string& path);
bool isFile(const std::string& path);
/** Deletes a file or a whole folder; one that isn't there is fine. True when nothing is left at `path`. */
bool removeAll(const std::string& path);

struct FileStat {
  std::int64_t size = 0;
  std::int64_t mtimeMs = 0;
  /** Nanoseconds. `mtimeMs` is cut off to whole milliseconds, `roundedMtime` rounded to the nearest. */
  std::int64_t mtimeNs = 0;
  std::int64_t ctimeMs = 0;
  std::int64_t birthtimeMs = 0;
  std::uint64_t device = 0;
  std::uint64_t inode = 0;
  unsigned mode = 0;
  bool isDir = false;
  bool isFile = false;
  bool isLink = false;
  /** How the database holds the date of a media file or sidecar. */
  std::int64_t roundedMtime() const { return (mtimeNs + 500000) / 1000000; }
};
/** Null when there is nothing there (or it can't be looked at). Follows links unless `link`. */
std::optional<FileStat> statFile(const std::string& path, bool link = false);

enum class Presence { There, Gone, Unknown };
/**
 * Whether a file is there. `Gone` only when the system says so: a folder that can't be read or a network
 * drive that doesn't answer is `Unknown`, and `why` gets the reason.
 */
Presence lookFor(const std::string& path, std::string* why = nullptr);

struct DirEntry {
  std::string name;
  bool isDir = false;
  bool isFile = false;
  bool isLink = false;
};
/** The entries of a folder, unsorted. Throws when it can't be read. Links are not followed. */
std::vector<DirEntry> listDir(const std::string& path);

/** Throws std::filesystem::filesystem_error / std::runtime_error with the path in the message. */
std::string readFile(const std::string& path);
/** The first `n` bytes at most. */
std::string readHead(const std::string& path, std::size_t n);
void writeFile(const std::string& path, std::string_view data);
/** Written next to it and renamed over it, so nobody ever reads half a file. */
void writeFileAtomic(const std::string& path, std::string_view data);
void makeDirs(const std::string& path);
/** Replaces `to`. */
void renameFile(const std::string& from, const std::string& to);
/** The same, but false when the two are on different drives. Never turns into a copy, which Windows would do. */
bool tryRename(const std::string& from, const std::string& to);
/** Replaces `to`. A failure can leave part of the copy. */
void copyFile(const std::string& from, const std::string& to);
/** Deletes one file; one that isn't there is fine. Throws when it stays. */
void removeFile(const std::string& path);
/** Flush a file, or a folder's own entries, to the disk. Best effort: some network drives refuse. */
void syncToDisk(const std::string& path);
/** Last-modified time in milliseconds. */
void setMtime(const std::string& path, std::int64_t ms);
void setMtimeNs(const std::string& path, std::int64_t ns);

/** The running program, and its folder. */
std::string executablePath();
std::string homeDir();
/** A folder for short-lived files, created: <temp>/sakuya-<name>-XXXX. The caller deletes it. */
std::string makeTempDir(std::string_view name, const std::string& parent = {});

/** The full path of a program: one shipped next to ours, else on PATH. Null when there is none. */
std::optional<std::string> findProgram(const std::string& name);

}  // namespace sakuya
