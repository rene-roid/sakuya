/*
 * Cosine scores for search by description: one query against every stored embedding. Built by
 * native/build.sh and loaded by src/lib/nativeVectors.ts, which does the same work in JavaScript, about
 * five times slower, where this is missing or the processor lacks what it needs.
 */
#include <stdint.h>

#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

#if defined(__x86_64__)
#include <immintrin.h>

EXPORT int32_t vectors_supported(void) {
  __builtin_cpu_init();
  return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("f16c");
}

#define LOAD_HALF(p) _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(p)))

__attribute__((target("avx2,fma,f16c"))) static float dot(const uint16_t *row, const float *query, int32_t dims) {
  __m256 a = _mm256_setzero_ps(), b = a;
  int32_t d = 0;
  for (; d + 16 <= dims; d += 16) {
    a = _mm256_fmadd_ps(LOAD_HALF(row + d), _mm256_loadu_ps(query + d), a);
    b = _mm256_fmadd_ps(LOAD_HALF(row + d + 8), _mm256_loadu_ps(query + d + 8), b);
  }
  float lanes[8];
  _mm256_storeu_ps(lanes, _mm256_add_ps(a, b));
  float sum = 0;
  for (int i = 0; i < 8; i++) sum += lanes[i];
  for (; d < dims; d++) sum += _cvtsh_ss(row[d]) * query[d];
  return sum;
}

#elif defined(__aarch64__)
#include <arm_neon.h>

EXPORT int32_t vectors_supported(void) { return 1; }

#define LOAD_HALF(p) vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(p)))

static float dot(const uint16_t *row, const float *query, int32_t dims) {
  float32x4_t a = vdupq_n_f32(0), b = a;
  int32_t d = 0;
  for (; d + 8 <= dims; d += 8) {
    a = vfmaq_f32(a, LOAD_HALF(row + d), vld1q_f32(query + d));
    b = vfmaq_f32(b, LOAD_HALF(row + d + 4), vld1q_f32(query + d + 4));
  }
  float sum = vaddvq_f32(vaddq_f32(a, b));
  for (; d < dims; d++) sum += vgetq_lane_f32(vcvt_f32_f16(vreinterpret_f16_u16(vdup_n_u16(row[d]))), 0) * query[d];
  return sum;
}

#else
EXPORT int32_t vectors_supported(void) { return 0; }
static float dot(const uint16_t *row, const float *query, int32_t dims) { return 0; }
#endif

/* scores[i] = row i of `rows` (count x dims float16, row-major) . query */
EXPORT void vectors_score(const uint16_t *rows, const float *query, int32_t count, int32_t dims, double *scores) {
  for (int32_t i = 0; i < count; i++) scores[i] = dot(rows + (int64_t)i * dims, query, dims);
}
