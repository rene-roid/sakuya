#include "core/vectors.hpp"

#include <bit>
#include <cmath>
#include <limits>
#include <memory>

#if defined(__x86_64__) || defined(_M_X64)
#define SAKUYA_AVX2
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#define SAKUYA_NEON
#include <arm_neon.h>
#endif

namespace sakuya {
namespace {

/** Every float16's value, for decoding by lookup. */
const float* halfTable() {
  static const std::unique_ptr<float[]> table = [] {
    auto all = std::make_unique<float[]>(65536);
    for (int h = 0; h < 65536; h++) all[h] = fromHalf(std::uint16_t(h));
    return all;
  }();
  return table.get();
}

/** Eight running sums, which a compiler turns into the vector instructions every processor of its kind has. */
template <class At>
float sumProducts(At at, const float* b, std::size_t dims) {
  float sums[8] = {};
  std::size_t d = 0;
  for (; d + 8 <= dims; d += 8)
    for (std::size_t i = 0; i < 8; i++) sums[i] += at(d + i) * b[d + i];
  float sum = 0;
  for (const float s : sums) sum += s;
  for (; d < dims; d++) sum += at(d) * b[d];
  return sum;
}

#ifdef SAKUYA_AVX2

// Asked for per function, so that the program itself still starts on a processor without them.
#if defined(__GNUC__) || defined(__clang__)
#define WITH_AVX2 __attribute__((target("avx2,fma,f16c")))
#else
#define WITH_AVX2
#endif

/** AVX2 and FMA; whatever has AVX2 also converts float16. */
bool supported() {
#ifdef _MSC_VER
  int r[4];
  __cpuid(r, 0);
  if (r[0] < 7) return false;
  __cpuid(r, 1);
  constexpr int FMA = 1 << 12, OSXSAVE = 1 << 27, F16C = 1 << 29;
  if ((r[2] & (FMA | OSXSAVE | F16C)) != (FMA | OSXSAVE | F16C)) return false;
  // The system has to save the wide registers too.
  if ((_xgetbv(0) & 6) != 6) return false;
  __cpuidex(r, 7, 0);
  return r[1] & (1 << 5);
#else
  return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
}

WITH_AVX2 float addUp(__m256 a, __m256 b) {
  float lanes[8];
  _mm256_storeu_ps(lanes, _mm256_add_ps(a, b));
  float sum = 0;
  for (const float lane : lanes) sum += lane;
  return sum;
}
WITH_AVX2 float dotFast(const float* a, const float* b, std::size_t dims) {
  __m256 x = _mm256_setzero_ps(), y = x;
  std::size_t d = 0;
  for (; d + 16 <= dims; d += 16) {
    x = _mm256_fmadd_ps(_mm256_loadu_ps(a + d), _mm256_loadu_ps(b + d), x);
    y = _mm256_fmadd_ps(_mm256_loadu_ps(a + d + 8), _mm256_loadu_ps(b + d + 8), y);
  }
  float sum = addUp(x, y);
  for (; d < dims; d++) sum += a[d] * b[d];
  return sum;
}
WITH_AVX2 __m256 loadHalf(const std::uint16_t* p) { return _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))); }
WITH_AVX2 float dotHalfFast(const std::uint16_t* a, const float* b, std::size_t dims) {
  __m256 x = _mm256_setzero_ps(), y = x;
  std::size_t d = 0;
  for (; d + 16 <= dims; d += 16) {
    x = _mm256_fmadd_ps(loadHalf(a + d), _mm256_loadu_ps(b + d), x);
    y = _mm256_fmadd_ps(loadHalf(a + d + 8), _mm256_loadu_ps(b + d + 8), y);
  }
  float sum = addUp(x, y);
  for (; d < dims; d++) sum += _mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128(a[d]))) * b[d];
  return sum;
}

#elif defined(SAKUYA_NEON)

bool supported() { return true; }

float dotFast(const float* a, const float* b, std::size_t dims) {
  float32x4_t x = vdupq_n_f32(0), y = x;
  std::size_t d = 0;
  for (; d + 8 <= dims; d += 8) {
    x = vfmaq_f32(x, vld1q_f32(a + d), vld1q_f32(b + d));
    y = vfmaq_f32(y, vld1q_f32(a + d + 4), vld1q_f32(b + d + 4));
  }
  float sum = vaddvq_f32(vaddq_f32(x, y));
  for (; d < dims; d++) sum += a[d] * b[d];
  return sum;
}
float32x4_t loadHalf(const std::uint16_t* p) { return vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(p))); }
float dotHalfFast(const std::uint16_t* a, const float* b, std::size_t dims) {
  float32x4_t x = vdupq_n_f32(0), y = x;
  std::size_t d = 0;
  for (; d + 8 <= dims; d += 8) {
    x = vfmaq_f32(x, loadHalf(a + d), vld1q_f32(b + d));
    y = vfmaq_f32(y, loadHalf(a + d + 4), vld1q_f32(b + d + 4));
  }
  float sum = vaddvq_f32(vaddq_f32(x, y));
  for (; d < dims; d++) sum += fromHalf(a[d]) * b[d];
  return sum;
}

#else

bool supported() { return false; }
constexpr auto dotFast = dotPlain;
constexpr auto dotHalfFast = dotHalfPlain;

#endif

const bool fast = supported();

}  // namespace

std::uint16_t toHalf(float value) {
  const auto x = std::bit_cast<std::uint32_t>(value);
  const std::uint32_t sign = x >> 16 & 0x8000, exponent = x >> 23 & 0xFF;
  std::uint32_t mantissa = x & 0x7FFFFF;
  if (exponent == 0xFF) return std::uint16_t(sign | 0x7C00 | (mantissa ? 0x200 : 0));
  const int e = int(exponent) - 127 + 15;
  if (e >= 0x1F) return std::uint16_t(sign | 0x7C00);
  auto rounded = [](std::uint32_t half, std::uint32_t rest, std::uint32_t middle) {
    return half + (rest > middle || (rest == middle && (half & 1)));
  };
  if (e <= 0) {
    if (e < -10) return std::uint16_t(sign);
    mantissa |= 0x800000;
    const int shift = 14 - e;
    return std::uint16_t(sign | rounded(mantissa >> shift, mantissa & ((1u << shift) - 1), 1u << (shift - 1)));
  }
  return std::uint16_t(rounded(sign | std::uint32_t(e) << 10 | mantissa >> 13, mantissa & 0x1FFF, 0x1000));
}

float fromHalf(std::uint16_t half) {
  const float sign = half & 0x8000 ? -1.0f : 1.0f;
  const int exponent = half >> 10 & 0x1F, mantissa = half & 0x3FF;
  if (exponent == 0) return sign * std::ldexp(float(mantissa), -24);
  if (exponent == 0x1F) return mantissa ? std::numeric_limits<float>::quiet_NaN() : sign * std::numeric_limits<float>::infinity();
  return sign * std::ldexp(float(1024 + mantissa), exponent - 25);
}

std::vector<std::uint8_t> packFloat16(std::span<const float> values) {
  std::vector<std::uint8_t> out(values.size() * 2);
  for (std::size_t i = 0; i < values.size(); i++) {
    const std::uint16_t half = toHalf(values[i]);
    out[i * 2] = std::uint8_t(half);
    out[i * 2 + 1] = std::uint8_t(half >> 8);
  }
  return out;
}

std::vector<float> unpackFloat16(std::span<const std::uint8_t> bytes) {
  const float* table = halfTable();
  std::vector<float> out(bytes.size() / 2);
  for (std::size_t i = 0; i < out.size(); i++) out[i] = table[bytes[i * 2] | bytes[i * 2 + 1] << 8];
  return out;
}

std::vector<float> normalize(std::span<const float> v) {
  double sum = 0;
  for (const float x : v) sum += double(x) * x;
  const double norm = sum > 0 ? std::sqrt(sum) : 1;
  std::vector<float> out(v.size());
  for (std::size_t i = 0; i < v.size(); i++) out[i] = float(v[i] / norm);
  return out;
}

float dotPlain(const float* a, const float* b, std::size_t dims) {
  return sumProducts([a](std::size_t i) { return a[i]; }, b, dims);
}
float dotHalfPlain(const std::uint16_t* a, const float* b, std::size_t dims) {
  return sumProducts([a, table = halfTable()](std::size_t i) { return table[a[i]]; }, b, dims);
}

bool vectorsAccelerated() { return fast; }
float dot(const float* a, const float* b, std::size_t dims) { return fast ? dotFast(a, b, dims) : dotPlain(a, b, dims); }
float dotHalf(const std::uint16_t* a, const float* b, std::size_t dims) { return fast ? dotHalfFast(a, b, dims) : dotHalfPlain(a, b, dims); }

}  // namespace sakuya
