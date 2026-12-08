#include "remote_desktop/viewer/viewport.h"

#include <algorithm>
#include <cmath>

namespace remote_desktop {

VideoRect FitVideo(double view_width,
                   double view_height,
                   int frame_width,
                   int frame_height,
                   double backing_scale) {
  if (view_width <= 0 || view_height <= 0 || frame_width <= 0 ||
      frame_height <= 0 || !(backing_scale > 0) ||
      !std::isfinite(backing_scale)) {
    return {};
  }
  const double pixel_width = std::floor(view_width * backing_scale);
  const double pixel_height = std::floor(view_height * backing_scale);
  if (!std::isfinite(pixel_width) || !std::isfinite(pixel_height) ||
      pixel_width < 1 || pixel_height < 1) {
    return {};
  }
  // Fill the limiting axis exactly, rounding the other one to a physical pixel.
  double width = pixel_width;
  double height = pixel_height;
  if (pixel_width * frame_height <= pixel_height * frame_width) {
    height = std::max(1.0, std::floor(pixel_width * frame_height / frame_width));
  } else {
    width = std::max(1.0, std::floor(pixel_height * frame_width / frame_height));
  }
  return {std::floor((pixel_width - width) / 2) / backing_scale,
          std::floor((pixel_height - height) / 2) / backing_scale,
          width / backing_scale, height / backing_scale};
}

float FractionalPosition(double position,
                         double origin,
                         double extent,
                         double backing_scale) {
  return std::clamp((position - origin) * backing_scale /
                        std::max(1.0, extent * backing_scale - 1),
                    0.0, 1.0);
}

}  // namespace remote_desktop
