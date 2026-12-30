#pragma once
#include <string>
#include <string_view>

#include "core/db.hpp"

namespace sakuya {

/**
 * A 64-bit dHash is stored as 16 hex digits and, for finding similar ones, as eight 8-bit bands. Two hashes
 * less than 8 bits apart must share a band, so looking up each band finds all of those; at 8 to 10 bits a
 * few are missed (98.4% found on a 30k library), for a query of 11 ms instead of 146.
 */
constexpr int PHASH_BANDS = 8;

/** The bands of a hash, or nulls when it isn't one. */
Values phashBands(std::string_view hex);
/** "phash_b0=?, … phash_b7=?", to bind `phashBands` to. Always write them along with the hash. */
#define PHASH_BANDS_SET "phash_b0=?,phash_b1=?,phash_b2=?,phash_b3=?,phash_b4=?,phash_b5=?,phash_b6=?,phash_b7=?"

/** Bits that differ. */
int hammingDistance(std::string_view a, std::string_view b);

/** The dHash of a picture file. Let go of the app lock first. */
std::string computeDHash(const std::string& path);

}  // namespace sakuya
