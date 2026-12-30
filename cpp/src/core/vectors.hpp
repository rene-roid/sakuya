#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sakuya {

/**
 * Embeddings: vectors of 512 or 768 numbers, stored as little-endian float16 to halve the database. What
 * goes through all of them for one search uses the processor's vector instructions where it has them.
 */

/** IEEE 754 half precision, rounded to the nearest, ties to even. */
std::uint16_t toHalf(float value);
float fromHalf(std::uint16_t half);

std::vector<std::uint8_t> packFloat16(std::span<const float> values);
std::vector<float> unpackFloat16(std::span<const std::uint8_t> bytes);

/** Scaled to length 1. */
std::vector<float> normalize(std::span<const float> v);

/** The dot product: for unit vectors, their cosine similarity. */
float dot(const float* a, const float* b, std::size_t dims);
/** The same with one side still in float16: half the memory to go through, and decoding costs less than that. */
float dotHalf(const std::uint16_t* a, const float* b, std::size_t dims);

/** For tests: whether the vector instructions are in use, and the plain versions they stand in for. */
bool vectorsAccelerated();
float dotPlain(const float* a, const float* b, std::size_t dims);
float dotHalfPlain(const std::uint16_t* a, const float* b, std::size_t dims);

}  // namespace sakuya
