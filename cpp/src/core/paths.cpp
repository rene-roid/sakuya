#include "core/paths.hpp"

#include <algorithm>
#include <fstream>

#include "core/util.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#else
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <pwd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace sakuya {
namespace fs = std::filesystem;

fs::path P(std::string_view path) {
#ifdef _WIN32
  return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size()));
#else
  return fs::path(path);
#endif
}

std::string S(const fs::path& path) {
#ifdef _WIN32
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
  return path.native();
#endif
}

static bool isSep(char c) {
#ifdef _WIN32
  return c == '/' || c == '\\';
#else
  return c == '/';
#endif
}

/** Length of "/", "C:\" or "\\server\share\" at the start. */
static std::size_t rootLength(std::string_view p) {
#ifdef _WIN32
  if (p.size() >= 2 && isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':') return p.size() > 2 && isSep(p[2]) ? 3 : 2;
  if (p.size() > 2 && isSep(p[0]) && isSep(p[1])) {
    std::size_t at = 2;
    for (int part = 0; part < 2; part++) {
      while (at < p.size() && !isSep(p[at])) at++;
      if (at < p.size()) at++;
    }
    return at;
  }
#endif
  return !p.empty() && isSep(p[0]) ? 1 : 0;
}

std::string dirname(std::string_view p) {
  const auto root = rootLength(p);
  std::size_t end = p.size();
  while (end > root && isSep(p[end - 1])) end--;
  while (end > root && !isSep(p[end - 1])) end--;
  while (end > root && isSep(p[end - 1])) end--;
  return end ? std::string(p.substr(0, end)) : ".";
}

std::string basename(std::string_view p) {
  const auto root = rootLength(p);
  std::size_t end = p.size();
  while (end > root && isSep(p[end - 1])) end--;
  std::size_t from = end;
  while (from > root && !isSep(p[from - 1])) from--;
  return std::string(p.substr(from, end - from));
}

std::string extname(std::string_view p) {
  const std::string base = basename(p);
  const auto dot = base.rfind('.');
  if (dot == std::string::npos || base.find_first_not_of('.') == std::string::npos || dot == 0) return "";
  if (base.find_first_not_of('.') > dot) return "";
  return base.substr(dot);
}

std::string lowerExt(std::string_view path) { return asciiLower(extname(path)); }

/** Resolves "." and "..", merges separators. */
static std::string normalize(std::string_view p) {
  const auto rootSize = rootLength(p);
  std::string root(p.substr(0, rootSize));
#ifdef _WIN32
  std::replace(root.begin(), root.end(), '/', '\\');
#endif
  std::vector<std::string_view> parts;
  std::size_t at = rootSize;
  while (at < p.size()) {
    std::size_t end = at;
    while (end < p.size() && !isSep(p[end])) end++;
    const auto part = p.substr(at, end - at);
    if (part == "..") {
      if (!parts.empty() && parts.back() != "..") parts.pop_back();
      else if (!rootSize) parts.push_back(part);
    } else if (!part.empty() && part != ".") {
      parts.push_back(part);
    }
    at = end + 1;
  }
  std::string out = root;
  for (std::size_t i = 0; i < parts.size(); i++) {
    if (i) out += SEP;
    out += parts[i];
  }
  return out.empty() ? "." : out;
}

std::string joinPath(std::string_view a, std::string_view b) {
  if (a.empty()) return normalize(b);
  if (b.empty()) return normalize(a);
  return normalize(std::string(a) + SEP + std::string(b));
}

bool isAbsolute(std::string_view p) {
#ifdef _WIN32
  const auto root = rootLength(p);
  return root && isSep(p[root - 1]);
#else
  return rootLength(p) > 0;
#endif
}

std::string resolvePath(std::string_view path, std::string_view base) {
  if (isAbsolute(path)) return normalize(path);
  std::string from = base.empty() ? S(fs::current_path()) : std::string(base);
  if (!isAbsolute(from)) from = joinPath(S(fs::current_path()), from);
  return joinPath(from, path);
}

bool isUnder(std::string_view child, std::string_view root) {
  if (child == root) return true;
  if (!startsWith(child, root)) return false;
  // A file system root ("/", "C:\") already ends in the separator.
  return (!root.empty() && root.back() == SEP) || child[root.size()] == SEP;
}

bool exists(const std::string& path) {
  std::error_code ec;
  return fs::exists(P(path), ec);
}
bool isDirectory(const std::string& path) {
  std::error_code ec;
  return fs::is_directory(P(path), ec);
}
bool isFile(const std::string& path) {
  std::error_code ec;
  return fs::is_regular_file(P(path), ec);
}
bool removeAll(const std::string& path) {
  std::error_code ec;
  fs::remove_all(P(path), ec);
  return !ec;
}

#ifdef _WIN32
static i64 fileTimeMs(const FILETIME& t) {
  const u64 ticks = u64(t.dwHighDateTime) << 32 | t.dwLowDateTime;
  return i64(ticks / 10000) - 11644473600000LL;
}
std::optional<FileStat> statFile(const std::string& path, bool link) {
  HANDLE h = CreateFileW(P(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0), nullptr);
  if (h == INVALID_HANDLE_VALUE) return std::nullopt;
  BY_HANDLE_FILE_INFORMATION info;
  FILE_BASIC_INFO basic{};
  const bool ok = GetFileInformationByHandle(h, &info);
  GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic);
  CloseHandle(h);
  if (!ok) return std::nullopt;
  FileStat out;
  out.size = i64(u64(info.nFileSizeHigh) << 32 | info.nFileSizeLow);
  out.mtimeMs = fileTimeMs(info.ftLastWriteTime);
  out.mtimeNs = (i64(u64(info.ftLastWriteTime.dwHighDateTime) << 32 | info.ftLastWriteTime.dwLowDateTime) - 116444736000000000LL) * 100;
  out.ctimeMs = basic.ChangeTime.QuadPart / 10000 - 11644473600000LL;
  out.birthtimeMs = fileTimeMs(info.ftCreationTime);
  out.device = info.dwVolumeSerialNumber;
  out.inode = u64(info.nFileIndexHigh) << 32 | info.nFileIndexLow;
  out.isLink = info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && link;
  out.isDir = info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
  out.isFile = !out.isDir && !out.isLink;
  return out;
}
#else
std::optional<FileStat> statFile(const std::string& path, bool link) {
  FileStat out;
#ifdef __linux__
  // statx for the creation time, which stat() doesn't have on Linux.
  struct statx st;
  if (statx(AT_FDCWD, path.c_str(), link ? AT_SYMLINK_NOFOLLOW : 0, STATX_BASIC_STATS | STATX_BTIME, &st)) return std::nullopt;
  auto ms = [](const statx_timestamp& t) { return i64(t.tv_sec) * 1000 + t.tv_nsec / 1000000; };
  out.size = i64(st.stx_size);
  out.mtimeMs = ms(st.stx_mtime);
  out.mtimeNs = i64(st.stx_mtime.tv_sec) * 1000000000 + st.stx_mtime.tv_nsec;
  out.ctimeMs = ms(st.stx_ctime);
  out.birthtimeMs = st.stx_mask & STATX_BTIME ? ms(st.stx_btime) : out.ctimeMs;
  // The number stat() gives, which is what the database already holds.
  out.device = (u64(st.stx_dev_minor) & 0xff) | (u64(st.stx_dev_major) & 0xfff) << 8 | (u64(st.stx_dev_minor) & ~0xffULL) << 12;
  out.inode = st.stx_ino;
  out.mode = st.stx_mode;
#else
  struct stat st;
  if (link ? lstat(path.c_str(), &st) : stat(path.c_str(), &st)) return std::nullopt;
  auto ms = [](const timespec& t) { return i64(t.tv_sec) * 1000 + t.tv_nsec / 1000000; };
  out.size = st.st_size;
  out.mtimeMs = ms(st.st_mtimespec);
  out.mtimeNs = i64(st.st_mtimespec.tv_sec) * 1000000000 + st.st_mtimespec.tv_nsec;
  out.ctimeMs = ms(st.st_ctimespec);
  out.birthtimeMs = ms(st.st_birthtimespec);
  out.device = u64(st.st_dev);
  out.inode = st.st_ino;
  out.mode = st.st_mode;
#endif
  out.isDir = S_ISDIR(out.mode);
  out.isFile = S_ISREG(out.mode);
  out.isLink = S_ISLNK(out.mode);
  return out;
}
#endif

Presence lookFor(const std::string& path, std::string* why) {
#ifdef _WIN32
  if (GetFileAttributesW(P(path).c_str()) != INVALID_FILE_ATTRIBUTES) return Presence::There;
  const DWORD code = GetLastError();
  for (const DWORD gone : {ERROR_FILE_NOT_FOUND, ERROR_PATH_NOT_FOUND, ERROR_INVALID_NAME, ERROR_BAD_PATHNAME, ERROR_DIRECTORY, ERROR_INVALID_DRIVE})
    if (code == gone) return Presence::Gone;
  if (why) *why = std::system_category().message(int(code)) + " (" + path + ")";
#else
  if (!access(path.c_str(), F_OK)) return Presence::There;
  if (errno == ENOENT || errno == ENOTDIR) return Presence::Gone;
  if (why) *why = std::generic_category().message(errno) + " (" + path + ")";
#endif
  return Presence::Unknown;
}

std::vector<DirEntry> listDir(const std::string& path) {
  std::vector<DirEntry> out;
  for (const auto& entry : fs::directory_iterator(P(path))) {
    std::error_code ec;
    const auto type = entry.symlink_status(ec).type();
    out.push_back({S(entry.path().filename()), type == fs::file_type::directory, type == fs::file_type::regular,
                   type == fs::file_type::symlink});
  }
  return out;
}

static std::string readUpTo(const std::string& path, std::size_t limit) {
  std::ifstream in(P(path), std::ios::binary);
  if (!in) throw fs::filesystem_error("could not read", P(path), std::error_code(errno, std::generic_category()));
  std::string out;
  char buf[65536];
  while (out.size() < limit) {
    in.read(buf, static_cast<std::streamsize>(std::min(sizeof buf, limit - out.size())));
    if (in.gcount() <= 0) break;
    out.append(buf, static_cast<std::size_t>(in.gcount()));
  }
  // Not the end of the file but a failing disk: half a file must not pass for all of it.
  if (in.bad()) throw fs::filesystem_error("could not read", P(path), std::error_code(errno ? errno : EIO, std::generic_category()));
  return out;
}
std::string readFile(const std::string& path) { return readUpTo(path, SIZE_MAX); }
std::string readHead(const std::string& path, std::size_t n) { return readUpTo(path, n); }

void writeFile(const std::string& path, std::string_view data) {
  std::ofstream out(P(path), std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.flush();
  if (!out) throw fs::filesystem_error("could not write", P(path), std::error_code(errno, std::generic_category()));
}

void writeFileAtomic(const std::string& path, std::string_view data) {
  const std::string tmp = path + "." + toHex(randomBytes(4)) + ".tmp";
  try {
    writeFile(tmp, data);
    renameFile(tmp, path);
  } catch (...) {
    removeAll(tmp);
    throw;
  }
}

void makeDirs(const std::string& path) { fs::create_directories(P(path)); }
void renameFile(const std::string& from, const std::string& to) { fs::rename(P(from), P(to)); }

bool tryRename(const std::string& from, const std::string& to) {
#ifdef _WIN32
  if (MoveFileExW(P(from).c_str(), P(to).c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
  const int code = int(GetLastError());
  if (code == ERROR_NOT_SAME_DEVICE) return false;
  throw fs::filesystem_error("could not move", P(from), P(to), std::error_code(code, std::system_category()));
#else
  if (!::rename(from.c_str(), to.c_str())) return true;
  if (errno == EXDEV) return false;
  throw fs::filesystem_error("could not move", P(from), P(to), std::error_code(errno, std::generic_category()));
#endif
}
void copyFile(const std::string& from, const std::string& to) { fs::copy_file(P(from), P(to), fs::copy_options::overwrite_existing); }
void removeFile(const std::string& path) { fs::remove(P(path)); }

void syncToDisk(const std::string& path) {
#ifdef _WIN32
  HANDLE h = CreateFileW(P(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  FlushFileBuffers(h);
  CloseHandle(h);
#else
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  fsync(fd);
  ::close(fd);
#endif
}

void setMtime(const std::string& path, i64 ms) { setMtimeNs(path, ms * 1000000); }
void setMtimeNs(const std::string& path, i64 ns) {
#ifdef _WIN32
  // Windows counts in steps of 100 ns since 1601.
  const ULONGLONG ticks = ULONGLONG(ns / 100 + 116444736000000000);
  const FILETIME time{DWORD(ticks), DWORD(ticks >> 32)};
  HANDLE h = CreateFileW(P(path).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  const bool ok = h != INVALID_HANDLE_VALUE && SetFileTime(h, nullptr, nullptr, &time);
  const int code = int(GetLastError());
  if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
  if (!ok) throw fs::filesystem_error("could not set the date", P(path), std::error_code(code, std::system_category()));
#else
  const timespec times[2] = {{0, UTIME_OMIT}, {time_t(ns / 1000000000), long(ns % 1000000000)}};
  if (utimensat(AT_FDCWD, path.c_str(), times, 0))
    throw fs::filesystem_error("could not set the date", P(path), std::error_code(errno, std::generic_category()));
#endif
}

std::string executablePath() {
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  buf.resize(GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size())));
  return S(fs::path(buf));
#elif defined(__APPLE__)
  char buf[4096];
  std::uint32_t size = sizeof buf;
  if (_NSGetExecutablePath(buf, &size)) return "";
  return S(fs::weakly_canonical(buf));
#else
  std::error_code ec;
  return S(fs::read_symlink("/proc/self/exe", ec));
#endif
}

std::string homeDir() {
#ifdef _WIN32
  if (auto profile = getEnv("USERPROFILE"); profile && !profile->empty()) return *profile;
  PWSTR wide = nullptr;
  std::string out;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &wide))) out = S(fs::path(wide));
  CoTaskMemFree(wide);
  return out;
#else
  if (auto home = getEnv("HOME"); home && !home->empty()) return *home;
  const passwd* user = getpwuid(getuid());
  return user && user->pw_dir ? user->pw_dir : "/";
#endif
}

std::string makeTempDir(std::string_view name, const std::string& parent) {
  const std::string root = parent.empty() ? S(fs::temp_directory_path()) : parent;
  for (;;) {
    const std::string dir = joinPath(root, "sakuya-" + std::string(name) + "-" + toHex(randomBytes(6)));
    if (fs::create_directory(P(dir))) return dir;
  }
}

std::optional<std::string> findProgram(const std::string& name) {
#ifdef _WIN32
  const std::string file = lowerExt(name).empty() ? name + ".exe" : name;
  constexpr char LIST_SEP = ';';
#else
  const std::string& file = name;
  constexpr char LIST_SEP = ':';
#endif
  auto usable = [](const std::string& path) {
#ifdef _WIN32
    return isFile(path);
#else
    return isFile(path) && access(path.c_str(), X_OK) == 0;
#endif
  };
  const std::string here = dirname(executablePath());
  for (const auto& dir : {joinPath(here, "bin"), here})
    if (const auto path = joinPath(dir, file); usable(path)) return path;
  for (const auto& dir : split(getEnv("PATH").value_or(""), LIST_SEP))
    if (!dir.empty())
      if (const auto path = joinPath(dir, file); usable(path)) return path;
  return std::nullopt;
}

}  // namespace sakuya
