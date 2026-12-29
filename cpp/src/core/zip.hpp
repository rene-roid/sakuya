#pragma once
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace sakuya {

/** Reads a .zip file. Throws when it isn't one, or uses something it doesn't know: encryption, zip64. */
class ZipFile {
 public:
  struct Entry {
    std::string name;
    bool isDir = false;
    std::uint16_t method = 0;
    std::uint32_t crc = 0, packedSize = 0, size = 0, offset = 0;
  };
  explicit ZipFile(const std::string& path);
  const std::vector<Entry>& entries() const { return entries_; }
  /** The file's bytes, checked against its checksum. */
  std::string read(const Entry& entry);

 private:
  std::string bytesAt(std::uint64_t at, std::size_t n);
  std::ifstream in_;
  std::vector<Entry> entries_;
};

}  // namespace sakuya
