#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace sakuya {

/** SHA-256 in pieces, for files too big to hold. */
class Sha256 {
 public:
  Sha256();
  void update(std::string_view data);
  /** The 32 raw bytes. Call once. */
  std::string digest();

 private:
  void block(const std::uint8_t* p);
  std::array<std::uint32_t, 8> state_;
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t used_ = 0;
  std::uint64_t total_ = 0;
};

/** The same for SHA-512, 64 raw bytes. */
class Sha512 {
 public:
  Sha512();
  void update(std::string_view data);
  std::string digest();

 private:
  void block(const std::uint8_t* p);
  std::array<std::uint64_t, 8> state_;
  std::string rest_;
  std::uint64_t total_ = 0;
};

/** Not for secrets: it names file contents in the database. */
std::string sha1Hex(std::string_view data);
std::string hmacSha256Hex(std::string_view key, std::string_view message);
/** Takes the same time wherever the two differ. */
bool timingSafeEqual(std::string_view a, std::string_view b);

}  // namespace sakuya
