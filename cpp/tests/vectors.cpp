#include "core/vectors.hpp"

#include <cmath>
#include <cstring>

#include "helpers.hpp"

using namespace sakuya;
using namespace sakuya::test;

static const NoApp noApp(__FILE__);

namespace {
std::vector<float> someVector(std::size_t dims, unsigned seed) {
  std::vector<float> v(dims);
  for (float& x : v) {
    seed = seed * 1103515245 + 12345;
    x = float(seed >> 8 & 0xFFFF) / 65536 - 0.5f;
  }
  return normalize(v);
}
std::vector<std::uint16_t> halvesOf(const std::vector<float>& v) {
  const auto bytes = packFloat16(v);
  std::vector<std::uint16_t> out(v.size());
  std::memcpy(out.data(), bytes.data(), bytes.size());
  return out;
}
}  // namespace

TEST("float16 there and back within 1e-3") {
  auto v = someVector(768, 7);
  for (float& x : v) x *= 40;
  const auto packed = packFloat16(v);
  CHECK_EQ(packed.size(), 1536);
  const auto back = unpackFloat16(packed);
  for (std::size_t i = 0; i < v.size(); i++) CHECK(std::abs(back[i] - v[i]) / std::max(1.0f, std::abs(v[i])) < 1e-3);
  const std::vector<float> exact = {0, 1, -2, 0.5, 65504};
  CHECK(unpackFloat16(packFloat16(exact)) == exact);
}

TEST("every float16 survives the way through float") {
  for (unsigned h = 0; h < 65536; h++) {
    const float value = fromHalf(std::uint16_t(h));
    if (!std::isnan(value)) CHECK_EQ(toHalf(value), h);
  }
}

TEST("float16 rounds to the nearest, ties to even, and overflows to infinity") {
  CHECK_EQ(toHalf(1 + 1.0f / 2048), 0x3C00);
  CHECK_EQ(toHalf(1 + 3.0f / 2048), 0x3C02);
  CHECK_EQ(toHalf(65520), 0x7C00);
  CHECK_EQ(toHalf(-1e9f), 0xFC00);
  CHECK_EQ(toHalf(std::ldexp(1.0f, -25)), 0);
  CHECK_EQ(toHalf(std::ldexp(1.5f, -25)), 1);
}

TEST("the vector instructions give what the plain code gives, at any length") {
  for (const std::size_t dims : {1, 7, 8, 15, 16, 17, 31, 512, 768, 773}) {
    const auto a = someVector(dims, 1), b = someVector(dims, 2);
    const auto halves = halvesOf(a);
    double exact = 0;
    for (std::size_t i = 0; i < dims; i++) exact += double(a[i]) * b[i];
    CHECK(std::abs(dot(a.data(), b.data(), dims) - exact) < 1e-6);
    CHECK(std::abs(dotPlain(a.data(), b.data(), dims) - exact) < 1e-6);
    CHECK(std::abs(dotHalf(halves.data(), b.data(), dims) - dotHalfPlain(halves.data(), b.data(), dims)) < 1e-6);
    CHECK(std::abs(dotHalf(halves.data(), b.data(), dims) - exact) < 1e-3);
  }
}
