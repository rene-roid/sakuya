#pragma once
#include <vector>

namespace sakuya {

/** Corners in pixels. */
struct PixelBox {
  double x0, y0, x1, y1, score;
};
/**
 * Boxes from a YOLOv8 output laid out [4 + classes, anchors] (cx, cy, w, h, class scores), overlapping ones
 * dropped, in the coordinates of a `width` x `height` picture the model saw stretched to its square input.
 */
std::vector<PixelBox> decodeYolo(const float* output, std::size_t rows, std::size_t anchors, double threshold, int width, int height);

}  // namespace sakuya
