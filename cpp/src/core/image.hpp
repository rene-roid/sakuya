#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct _VipsImage;

namespace sakuya {

/** 8-bit pixels, row by row, `channels` bytes each. */
struct Pixels {
  std::vector<std::uint8_t> data;
  int width = 0;
  int height = 0;
  int channels = 0;
};

struct ImageInfo {
  /** As shown: already turned when the file says it is stored sideways. */
  int width = 0;
  int height = 0;
};

struct ImageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

enum class Fit {
  /** As large as fits in the box, its own shape. */
  Inside,
  /** Fills the box; what sticks out is cut off evenly. */
  Cover,
  /** Fits in the box, the rest is `background`. */
  Contain,
  /** Exactly the box, stretched. */
  Fill,
};

struct ImageOptions {
  /** 0 keeps the size. */
  int width = 0;
  int height = 0;
  Fit fit = Fit::Inside;
  bool withoutEnlargement = false;
  bool cubic = false;
  bool linear = false;
  bool grey = false;
  /** Put transparent parts on this colour. */
  std::optional<std::array<double, 3>> flatten;
  std::array<double, 3> background{0, 0, 0};
  struct Crop {
    int left, top, width, height;
  };
  /** Cut this out first, in the coordinates of the picture as shown. */
  std::optional<Crop> crop;
};

/**
 * A picture, decoded with libvips the way sharp did it: turned upright, converted to sRGB, and read at a
 * reduced size where the format allows. Same steps in the same order, so perceptual hashes and model
 * inputs match those already stored. First frame only for an animation. Nothing here needs the app lock:
 * let go of it first. Throws ImageError.
 */
class Image {
 public:
  static Image open(const std::string& path, const ImageOptions& = {});
  static Image fromBytes(std::string_view encoded, const ImageOptions& = {});
  static Image fromPixels(const Pixels& pixels, const ImageOptions& = {});
  /** Side by side, left to right. */
  static Image joinAcross(const std::vector<Image>& images);

  int width() const;
  int height() const;
  bool hasAlpha() const;
  /** RGB (or one channel for `grey`), any transparency dropped. */
  Pixels pixels() const;
  /** The mean of each channel, 0-255. */
  std::vector<double> means() const;
  void saveWebp(const std::string& path, int quality) const;
  std::string webp(int quality) const;
  void savePng(const std::string& path) const;

 private:
  explicit Image(_VipsImage* image);
  std::shared_ptr<_VipsImage> image_;
};

/** Reads the header only. */
ImageInfo imageInfo(const std::string& path);

/** `threads`: how many each picture may use. Call once, first. */
void initImages(const char* program, int threads);

/** Hand memory that decoding left unused back to the system. */
void trimHeap();

}  // namespace sakuya
