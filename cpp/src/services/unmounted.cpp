#include "services/media_files.hpp"

namespace sakuya {

std::optional<u64> deviceOf(const std::string& dir) {
  const auto stat = statFile(dir);
  return stat ? std::optional(stat->device) : std::nullopt;
}

std::optional<u64> FolderDevices::of(const std::string& dir, u64 fileDevice) {
  {
    std::lock_guard guard(mutex_);
    if (const auto it = known_.find(dir); it != known_.end() && it->second.file == fileDevice) return it->second.folder;
  }
  const auto folder = deviceOf(dir);
  if (folder) {
    std::lock_guard guard(mutex_);
    known_[dir] = {fileDevice, *folder};
  }
  return folder;
}

std::optional<std::string> fileIdOf(const std::string& file, const FileStat& stat, FolderDevices* folders) {
  const std::string dir = dirname(file);
  const auto device = folders ? folders->of(dir, stat.device) : deviceOf(dir);
  if (!device) return std::nullopt;
  return std::to_string(*device) + ":" + std::to_string(stat.inode);
}

std::optional<u64> deviceIn(const std::optional<std::string>& fileId) {
  if (!fileId) return std::nullopt;
  return u64(parseDigits(fileId->substr(0, fileId->find(':'))).value_or(0));
}

std::optional<std::string> nearestFolder(const std::string& file, const std::string& rootPath) {
  for (std::string dir = dirname(file); isUnder(dir, rootPath); dir = dirname(dir)) {
    if (exists(dir)) return dir;
    if (dir == rootPath) return std::nullopt;
  }
  return std::nullopt;
}

bool hiddenUnderMount(const std::string& dir, std::optional<u64> device) {
  if (!device) return false;
  for (std::string up = dirname(dir);; up = dirname(up)) {
    if (deviceOf(up) == device) return true;
    if (up == dirname(up)) return false;
  }
}

/** When an empty folder last changed; nothing for one with something in it or that can't be read. */
static std::optional<i64> emptySince(const std::string& dir) {
  std::error_code ec;
  if (!std::filesystem::is_empty(P(dir), ec) || ec) return std::nullopt;
  const auto stat = statFile(dir);
  return stat ? std::optional(stat->mtimeMs) : std::nullopt;
}

std::optional<std::string> unmountedFolder(const std::string& file, std::optional<i64> indexedAt, const std::string& rootPath,
                                           EmptyFolders* seen) {
  auto dir = nearestFolder(file, rootPath);
  if (!dir || !indexedAt) return std::nullopt;
  std::optional<i64> since;
  if (!seen) {
    since = emptySince(*dir);
  } else {
    auto it = seen->find(*dir);
    if (it == seen->end()) it = seen->emplace(*dir, emptySince(*dir)).first;
    since = it->second;
  }
  return since && *since < *indexedAt ? dir : std::nullopt;
}

}  // namespace sakuya
