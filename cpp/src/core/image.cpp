#include "core/image.hpp"

#include <vips/vips.h>

#include <algorithm>
#include <cmath>
#ifdef __GLIBC__
#include <malloc.h>
#endif

#include "core/util.hpp"

namespace sakuya {
namespace {

/** sharp's limit: 0x3FFF squared. */
constexpr double MAX_PIXELS = 268402689;

[[noreturn]] void fail() {
  char* text = vips_error_buffer_copy();
  std::string message = trim(text);
  g_free(text);
  throw ImageError(message.empty() ? "could not read the picture" : replaceAll(message, "\n", "; "));
}
void check(int code) {
  if (code) fail();
}

/** Owns one reference. */
class Ref {
 public:
  Ref() = default;
  explicit Ref(VipsImage* image) : image_(image) {}
  Ref(Ref&& other) noexcept : image_(other.release()) {}
  Ref& operator=(Ref&& other) noexcept {
    if (this != &other) {
      reset();
      image_ = other.release();
    }
    return *this;
  }
  ~Ref() { reset(); }
  VipsImage* get() const { return image_; }
  VipsImage* release() {
    VipsImage* image = image_;
    image_ = nullptr;
    return image;
  }
  /** For `vips_op(in, ref.out(), …)`. */
  template <class Op>
  void apply(Op op) {
    VipsImage* out = nullptr;
    check(op(image_, &out));
    reset();
    image_ = out;
  }

 private:
  void reset() {
    if (image_) g_object_unref(image_);
    image_ = nullptr;
  }
  VipsImage* image_ = nullptr;
};

/** Where a picture comes from, so it can be opened a second time at a reduced size. */
struct Source {
  std::string path;
  std::string_view bytes;

  std::string_view loader() const {
    const char* name = path.empty() ? vips_foreign_find_load_buffer(bytes.data(), bytes.size()) : vips_foreign_find_load(path.c_str());
    if (!name) fail();
    return name;
  }
  template <class... Options>
  Ref open(VipsAccess access, Options... options) const {
    VipsImage* image = path.empty() ? vips_image_new_from_buffer(bytes.data(), bytes.size(), "", "access", access, "fail_on",
                                                                 VIPS_FAIL_ON_WARNING, options..., nullptr)
                                    : vips_image_new_from_file(path.c_str(), "access", access, "fail_on", VIPS_FAIL_ON_WARNING,
                                                               options..., nullptr);
    if (!image) fail();
    if (double(vips_image_get_width(image)) * vips_image_get_height(image) > MAX_PIXELS) {
      g_object_unref(image);
      throw ImageError("Input image exceeds pixel limit");
    }
    return Ref(image);
  }
};

struct Shrink {
  double h = 1, v = 1;
};

Shrink resolveShrink(double width, double height, const ImageOptions& o, bool sideways) {
  if (sideways && o.fit != Fit::Fill) std::swap(width, height);
  double targetW = o.width, targetH = o.height;
  if (sideways && o.fit == Fit::Fill) std::swap(targetW, targetH);
  Shrink s{width / targetW, height / targetH};
  if (o.fit == Fit::Cover) s.h = s.v = std::min(s.h, s.v);
  else if (o.fit != Fit::Fill) s.h = s.v = std::max(s.h, s.v);
  if (o.withoutEnlargement) s = {std::max(1.0, s.h), std::max(1.0, s.v)};
  return {std::min(s.h, width), std::min(s.v, height)};
}

bool is16Bit(VipsInterpretation space) { return space == VIPS_INTERPRETATION_RGB16 || space == VIPS_INTERPRETATION_GREY16; }

void toSrgb(Ref& image) {
  const VipsInterpretation space = vips_image_get_interpretation(image.get());
  const bool profile = vips_image_get_typeof(image.get(), VIPS_META_ICC_NAME) != 0;
  if (profile && space != VIPS_INTERPRETATION_LABS && space != VIPS_INTERPRETATION_GREY16) {
    VipsImage* out = nullptr;
    // A broken profile is no reason to refuse the picture.
    if (vips_icc_transform(image.get(), &out, space == VIPS_INTERPRETATION_RGB16 ? "p3" : "srgb", "embedded", TRUE, "depth",
                           is16Bit(space) ? 16 : 8, "intent", VIPS_INTENT_PERCEPTUAL, nullptr))
      vips_error_clear();
    else image = Ref(out);
  } else if (space == VIPS_INTERPRETATION_CMYK) {
    image.apply([](VipsImage* in, VipsImage** out) {
      return vips_icc_transform(in, out, "srgb", "input_profile", "cmyk", "intent", VIPS_INTENT_PERCEPTUAL, nullptr);
    });
  }
}

/** An 8-bit colour in the range and channels of `image`. */
VipsArrayDouble* colourFor(const Ref& image, const std::array<double, 3>& colour, bool withAlpha = true) {
  const double scale = is16Bit(vips_image_get_interpretation(image.get())) ? 256 : 1;
  const int bands = vips_image_get_bands(image.get()) - (withAlpha ? 0 : 1);
  const double values[4] = {colour[0] * scale, colour[1] * scale, colour[2] * scale, 255 * scale};
  return vips_array_double_new(values, bands > 2 ? bands : 1);
}

void crop(Ref& image, int left, int top, int width, int height) {
  image.apply([&](VipsImage* in, VipsImage** out) { return vips_extract_area(in, out, left, top, width, height, nullptr); });
}

/** Pixels in memory, so later steps may read them in any order. */
void intoMemory(Ref& image) {
  VipsImage* out = vips_image_copy_memory(image.get());
  if (!out) fail();
  image = Ref(out);
}

Ref process(const Source* source, Ref image, const ImageOptions& o) {
  int orientation = vips_image_get_orientation(image.get());
  bool turned = orientation > 1;
  if (o.crop) {
    // The rectangle is in the coordinates of the upright picture, so that turn comes first.
    if (turned) {
      if (source) image = source->open(VIPS_ACCESS_RANDOM);
      image.apply([](VipsImage* in, VipsImage** out) { return vips_autorot(in, out, nullptr); });
      turned = false;
    }
    crop(image, o.crop->left, o.crop->top, o.crop->width, o.crop->height);
  }
  const bool sideways = turned && orientation >= 5;
  const bool resizes = o.width > 0 && o.height > 0;
  Shrink shrink;
  if (resizes) {
    shrink = resolveShrink(vips_image_get_width(image.get()), vips_image_get_height(image.get()), o, sideways);
    const double both = std::min(shrink.h, shrink.v);
    if (source && !o.crop && both > 1) {
      const auto loader = source->loader();
      if (loader.starts_with("VipsForeignLoadJpeg")) {
        int factor = both >= 8 ? 8 : both >= 4 ? 4 : both >= 2 ? 2 : 1;
        // libjpeg rounds sizes at exactly these factors.
        if (factor > 1 && int(both) == factor) factor /= 2;
        if (factor > 1) image = source->open(VIPS_ACCESS_SEQUENTIAL, "shrink", factor);
      } else if (loader.starts_with("VipsForeignLoadWebp")) {
        image = source->open(VIPS_ACCESS_SEQUENTIAL, "scale", 1.0 / both);
      }
      shrink = resolveShrink(vips_image_get_width(image.get()), vips_image_get_height(image.get()), o, sideways);
    }
  }

  toSrgb(image);
  if (o.flatten && vips_image_hasalpha(image.get())) {
    VipsArrayDouble* background = colourFor(image, *o.flatten, false);
    Finally free([&] { vips_area_unref(VIPS_AREA(background)); });
    image.apply([&](VipsImage* in, VipsImage** out) { return vips_flatten(in, out, "background", background, nullptr); });
  }
  if (o.grey)
    image.apply([](VipsImage* in, VipsImage** out) { return vips_colourspace(in, out, VIPS_INTERPRETATION_B_W, nullptr); });

  const bool scales = resizes && (shrink.h != 1 || shrink.v != 1);
  const bool premultiply = scales && vips_image_hasalpha(image.get());
  const VipsBandFormat format = vips_image_get_format(image.get());
  if (premultiply) {
    image.apply([](VipsImage* in, VipsImage** out) { return vips_premultiply(in, out, nullptr); });
    image.apply([&](VipsImage* in, VipsImage** out) { return vips_cast(in, out, format, nullptr); });
  }
  if (scales)
    image.apply([&](VipsImage* in, VipsImage** out) {
      return vips_resize(in, out, 1 / shrink.h, "vscale", 1 / shrink.v, "kernel",
                         o.cubic ? VIPS_KERNEL_CUBIC : o.linear ? VIPS_KERNEL_LINEAR : VIPS_KERNEL_LANCZOS3, nullptr);
    });
  if (turned) {
    intoMemory(image);
    image.apply([](VipsImage* in, VipsImage** out) { return vips_autorot(in, out, nullptr); });
  }

  if (resizes) {
    const int w = vips_image_get_width(image.get()), h = vips_image_get_height(image.get());
    if (o.fit == Fit::Contain && (w != o.width || h != o.height)) {
      VipsArrayDouble* background = colourFor(image, o.background);
      Finally free([&] { vips_area_unref(VIPS_AREA(background)); });
      const int outW = std::max(w, o.width), outH = std::max(h, o.height);
      image.apply([&](VipsImage* in, VipsImage** out) {
        return vips_embed(in, out, (o.width - w) / 2, (o.height - h) / 2, outW, outH, "extend", VIPS_EXTEND_BACKGROUND, "background",
                          background, nullptr);
      });
    } else if (o.fit == Fit::Cover && (w > o.width || h > o.height)) {
      const int outW = std::min(w, o.width), outH = std::min(h, o.height);
      crop(image, (w - outW + 1) / 2, (h - outH + 1) / 2, outW, outH);
    }
  }
  if (premultiply) {
    image.apply([](VipsImage* in, VipsImage** out) { return vips_unpremultiply(in, out, nullptr); });
    image.apply([&](VipsImage* in, VipsImage** out) { return vips_cast(in, out, format, nullptr); });
  }
  if (!o.grey && vips_image_get_interpretation(image.get()) != VIPS_INTERPRETATION_sRGB)
    image.apply([](VipsImage* in, VipsImage** out) { return vips_colourspace(in, out, VIPS_INTERPRETATION_sRGB, nullptr); });
  if (vips_image_get_format(image.get()) != VIPS_FORMAT_UCHAR)
    image.apply([](VipsImage* in, VipsImage** out) { return vips_cast(in, out, VIPS_FORMAT_UCHAR, nullptr); });
  // Read now: an error in the file surfaces here and not in whatever uses the picture later.
  intoMemory(image);
  return image;
}

}  // namespace

Image::Image(_VipsImage* image) : image_(image, [](VipsImage* i) { g_object_unref(i); }) {}

Image Image::open(const std::string& path, const ImageOptions& options) {
  const Source source{path, {}};
  return Image(process(&source, source.open(VIPS_ACCESS_SEQUENTIAL), options).release());
}
Image Image::fromBytes(std::string_view encoded, const ImageOptions& options) {
  const Source source{"", encoded};
  return Image(process(&source, source.open(VIPS_ACCESS_SEQUENTIAL), options).release());
}
Image Image::fromPixels(const Pixels& p, const ImageOptions& options) {
  VipsImage* image = vips_image_new_from_memory(p.data.data(), p.data.size(), p.width, p.height, p.channels, VIPS_FORMAT_UCHAR);
  if (!image) fail();
  Ref ref(image);
  ref.apply([&](VipsImage* in, VipsImage** out) {
    return vips_copy(in, out, "interpretation", p.channels < 3 ? VIPS_INTERPRETATION_B_W : VIPS_INTERPRETATION_sRGB, nullptr);
  });
  return Image(process(nullptr, std::move(ref), options).release());
}

Image Image::joinAcross(const std::vector<Image>& images) {
  std::vector<VipsImage*> in;
  for (const auto& image : images) in.push_back(image.image_.get());
  VipsImage* out = nullptr;
  check(vips_arrayjoin(in.data(), &out, int(in.size()), "across", int(in.size()), nullptr));
  Ref joined(out);
  intoMemory(joined);
  return Image(joined.release());
}

int Image::width() const { return vips_image_get_width(image_.get()); }
int Image::height() const { return vips_image_get_height(image_.get()); }
bool Image::hasAlpha() const { return vips_image_hasalpha(image_.get()); }

Pixels Image::pixels() const {
  VipsImage* image = image_.get();
  const auto* data = static_cast<const std::uint8_t*>(vips_image_get_data(image));
  if (!data) fail();
  const int bands = vips_image_get_bands(image);
  Pixels out{{}, width(), height(), bands == 2 ? 1 : std::min(bands, 3)};
  const std::size_t count = std::size_t(out.width) * out.height;
  out.data.resize(count * out.channels);
  if (bands == out.channels) {
    std::copy_n(data, out.data.size(), out.data.begin());
  } else {
    for (std::size_t i = 0; i < count; i++)
      for (int c = 0; c < out.channels; c++) out.data[i * out.channels + c] = data[i * bands + c];
  }
  return out;
}

std::vector<double> Image::means() const {
  VipsImage* image = image_.get();
  const auto* data = static_cast<const std::uint8_t*>(vips_image_get_data(image));
  if (!data) fail();
  const int bands = vips_image_get_bands(image);
  const std::size_t count = std::size_t(width()) * height();
  std::vector<double> out(bands);
  for (int b = 0; b < bands; b++) {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < count; i++) sum += data[i * bands + b];
    out[b] = count ? double(sum) / double(count) : 0;
  }
  return out;
}

void Image::saveWebp(const std::string& path, int quality) const {
  check(vips_webpsave(image_.get(), path.c_str(), "Q", quality, "effort", 4, "keep", VIPS_FOREIGN_KEEP_NONE, nullptr));
}
void Image::savePng(const std::string& path) const {
  check(vips_pngsave(image_.get(), path.c_str(), "keep", VIPS_FOREIGN_KEEP_NONE, nullptr));
}
std::string Image::webp(int quality) const {
  void* data = nullptr;
  std::size_t size = 0;
  check(vips_webpsave_buffer(image_.get(), &data, &size, "Q", quality, "effort", 4, "keep", VIPS_FOREIGN_KEEP_NONE, nullptr));
  std::string out(static_cast<char*>(data), size);
  g_free(data);
  return out;
}

ImageInfo imageInfo(const std::string& path) {
  const Ref image = Source{path, {}}.open(VIPS_ACCESS_SEQUENTIAL);
  ImageInfo info{vips_image_get_width(image.get()), vips_image_get_height(image.get())};
  if (vips_image_get_orientation(image.get()) >= 5) std::swap(info.width, info.height);
  return info;
}

void initImages(const char* program, int threads) {
  if (VIPS_INIT(program)) fail();
  vips_concurrency_set(threads);
  // The cache goes by file name, so a picture replaced on disk would keep its old thumbnail, size and
  // hash until a restart. Every file is decoded once or twice: there is nothing to speed up.
  vips_cache_set_max(0);
}

void trimHeap() {
#ifdef __GLIBC__
  malloc_trim(0);
#endif
}

}  // namespace sakuya
