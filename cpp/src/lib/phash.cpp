#include "lib/phash.hpp"

#include <bit>
#include <charconv>

#include "core/image.hpp"

namespace sakuya {

static std::optional<u64> parseHash(std::string_view hex) {
  u64 value = 0;
  if (hex.size() != 16) return std::nullopt;
  const auto [end, ec] = std::from_chars(hex.data(), hex.data() + 16, value, 16);
  return ec == std::errc() && end == hex.data() + 16 ? std::optional(value) : std::nullopt;
}

Values phashBands(std::string_view hex) {
  const auto hash = parseHash(hex);
  Values out(PHASH_BANDS, nullptr);
  if (hash)
    for (int i = 0; i < PHASH_BANDS; i++) out[i] = static_cast<i64>(*hash >> (56 - i * 8) & 255);
  return out;
}

int hammingDistance(std::string_view a, std::string_view b) {
  const auto x = parseHash(a), y = parseHash(b);
  return x && y ? std::popcount(*x ^ *y) : 64;
}

std::string computeDHash(const std::string& path) {
  ImageOptions o;
  o.width = 9;
  o.height = 8;
  o.fit = Fit::Fill;
  o.grey = true;
  o.flatten = {0, 0, 0};
  const Pixels p = Image::open(path, o).pixels();
  // Each pixel against its right neighbour.
  u64 hash = 0;
  for (int y = 0; y < 8; y++)
    for (int x = 0; x < 8; x++) hash = hash << 1 | (p.data[y * 9 + x] > p.data[y * 9 + x + 1]);
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(hash));
  return buf;
}

}  // namespace sakuya
