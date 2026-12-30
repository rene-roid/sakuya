#include "core/zip.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

#include "core/paths.hpp"

namespace sakuya {
namespace {

[[noreturn]] void broken() { throw std::runtime_error("the zip file is damaged"); }

/** Far above any picture; keeps a crafted file from asking for gigabytes. */
constexpr std::uint32_t MAX_ENTRY = 512u << 20;

std::uint32_t number(const std::string& s, std::size_t at, int bytes) {
  if (at + std::size_t(bytes) > s.size()) broken();
  std::uint32_t out = 0;
  for (int i = bytes; i--;) out = out << 8 | static_cast<unsigned char>(s[at + std::size_t(i)]);
  return out;
}

std::uint32_t crc32(const std::string& data) {
  static const auto TABLE = [] {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; i++) {
      std::uint32_t c = i;
      for (int bit = 0; bit < 8; bit++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
      table[i] = c;
    }
    return table;
  }();
  std::uint32_t crc = ~0u;
  for (const char c : data) crc = TABLE[(crc ^ static_cast<unsigned char>(c)) & 255] ^ crc >> 8;
  return ~crc;
}

/** Raw deflate (RFC 1951), one bit at a time through the code lengths: slow, small, and only for a few MB. */
class Inflate {
 public:
  Inflate(const std::string& in, std::size_t size) : in_(in), size_(size) { out_.reserve(size); }

  std::string run() {
    for (bool last = false; !last;) {
      last = bits(1);
      switch (bits(2)) {
        case 0: stored(); break;
        case 1: fixed(); break;
        case 2: dynamic(); break;
        default: broken();
      }
    }
    return std::move(out_);
  }

 private:
  struct Codes {
    std::array<int, 16> count{};
    std::vector<int> symbols;
  };

  int bits(int n) {
    while (have_ < n) {
      if (at_ == in_.size()) broken();
      held_ |= std::uint32_t(static_cast<unsigned char>(in_[at_++])) << have_;
      have_ += 8;
    }
    const int value = int(held_ & ((1u << n) - 1));
    held_ >>= n;
    have_ -= n;
    return value;
  }
  void put(char c) {
    if (out_.size() == size_) broken();
    out_ += c;
  }

  static Codes codesFor(const int* lengths, int n) {
    Codes codes;
    for (int i = 0; i < n; i++) codes.count[std::size_t(lengths[i])]++;
    codes.count[0] = 0;
    int left = 1;
    for (int len = 1; len < 16; len++) {
      left = left * 2 - codes.count[std::size_t(len)];
      if (left < 0) broken();
    }
    for (int len = 1; len < 16; len++)
      for (int i = 0; i < n; i++)
        if (lengths[i] == len) codes.symbols.push_back(i);
    return codes;
  }
  int symbol(const Codes& codes) {
    int code = 0, first = 0, index = 0;
    for (std::size_t len = 1; len < 16; len++) {
      code |= bits(1);
      const int count = codes.count[len];
      if (code - count < first) return codes.symbols[std::size_t(index + code - first)];
      index += count;
      first = (first + count) * 2;
      code *= 2;
    }
    broken();
  }

  void stored() {
    held_ = 0, have_ = 0;
    const int length = bits(16);
    if (length != (~bits(16) & 0xFFFF)) broken();
    for (int i = 0; i < length; i++) put(char(bits(8)));
  }
  void fixed() {
    int lengths[288];
    for (int i = 0; i < 288; i++) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    int distances[30];
    std::fill_n(distances, 30, 5);
    block(codesFor(lengths, 288), codesFor(distances, 30));
  }
  void dynamic() {
    static constexpr std::size_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int literals = bits(5) + 257, distances = bits(5) + 1, used = bits(4) + 4;
    int lengths[320] = {};
    for (int i = 0; i < used; i++) lengths[ORDER[i]] = bits(3);
    const Codes meta = codesFor(lengths, 19);
    std::fill_n(lengths, 320, 0);
    for (int i = 0; i < literals + distances;) {
      const int s = symbol(meta);
      if (s < 16) {
        lengths[i++] = s;
        continue;
      }
      if (s == 16 && !i) broken();
      const int value = s == 16 ? lengths[i - 1] : 0;
      int times = s == 16 ? 3 + bits(2) : s == 17 ? 3 + bits(3) : 11 + bits(7);
      if (i + times > literals + distances) broken();
      while (times--) lengths[i++] = value;
    }
    block(codesFor(lengths, literals), codesFor(lengths + literals, distances));
  }
  void block(const Codes& literals, const Codes& distances) {
    static constexpr int LENGTH[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int LENGTH_BITS[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr int DISTANCE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    for (;;) {
      int s = symbol(literals);
      if (s < 256) {
        put(char(s));
        continue;
      }
      if (s == 256) return;
      s -= 257;
      if (s >= 29) broken();
      int length = LENGTH[s] + bits(LENGTH_BITS[s]);
      const int d = symbol(distances);
      if (d >= 30) broken();
      const auto distance = std::size_t(DISTANCE[d] + bits(d < 4 ? 0 : d / 2 - 1));
      if (distance > out_.size()) broken();
      while (length--) put(out_[out_.size() - distance]);
    }
  }

  const std::string& in_;
  std::size_t size_, at_ = 0;
  std::uint32_t held_ = 0;
  int have_ = 0;
  std::string out_;
};

}  // namespace

std::string ZipFile::bytesAt(std::uint64_t at, std::size_t n) {
  std::string out(n, '\0');
  in_.clear();
  in_.seekg(static_cast<std::streamoff>(at));
  in_.read(out.data(), static_cast<std::streamsize>(n));
  if (std::size_t(in_.gcount()) != n) broken();
  return out;
}

ZipFile::ZipFile(const std::string& path) : in_(P(path), std::ios::binary) {
  const auto stat = statFile(path);
  if (!in_ || !stat || stat->size < 22) broken();
  // The end record is the last thing in the file, but for a comment of up to 64 KB.
  const auto tailSize = std::size_t(std::min<std::int64_t>(stat->size, 22 + 65535));
  const std::string tail = bytesAt(std::uint64_t(stat->size) - tailSize, tailSize);
  const auto end = tail.rfind("PK\5\6", tail.size() - 22);
  if (end == std::string::npos) broken();
  const auto count = number(tail, end + 10, 2), size = number(tail, end + 12, 4), offset = number(tail, end + 16, 4);
  if (count == 0xFFFF || offset == 0xFFFFFFFF || std::int64_t(size) > stat->size) broken();
  const std::string list = bytesAt(offset, size);
  std::size_t at = 0;
  for (std::uint32_t i = 0; i < count; i++) {
    if (number(list, at, 4) != 0x02014b50 || number(list, at + 8, 2) & 1) broken();
    Entry e;
    e.method = std::uint16_t(number(list, at + 10, 2));
    e.crc = number(list, at + 16, 4);
    e.packedSize = number(list, at + 20, 4);
    e.size = number(list, at + 24, 4);
    e.offset = number(list, at + 42, 4);
    const auto nameSize = number(list, at + 28, 2);
    if (at + 46 + nameSize > list.size()) broken();
    e.name = list.substr(at + 46, nameSize);
    e.isDir = !e.name.empty() && e.name.back() == '/';
    entries_.push_back(std::move(e));
    at += 46 + nameSize + number(list, at + 30, 2) + number(list, at + 32, 2);
  }
}

std::string ZipFile::read(const Entry& e) {
  if (e.size > MAX_ENTRY || e.packedSize > MAX_ENTRY) broken();
  const std::string header = bytesAt(e.offset, 30);
  if (number(header, 0, 4) != 0x04034b50) broken();
  // The name and extra field are here too, and the extra field can differ from the one in the list.
  std::string data = bytesAt(std::uint64_t(e.offset) + 30 + number(header, 26, 2) + number(header, 28, 2), e.packedSize);
  if (e.method == 8) data = Inflate(data, e.size).run();
  else if (e.method != 0) broken();
  if (data.size() != e.size || crc32(data) != e.crc) broken();
  return data;
}

}  // namespace sakuya
