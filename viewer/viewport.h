#pragma once

namespace remote_desktop {

struct VideoRect {
  double x, y, width, height;
};

// Coordinates are in the same units as the platform's pointer events.
// Frame dimensions are pixels. backing_scale converts logical view units to
// physical pixels. The frame is scaled up or down to fit, with centered bars.
VideoRect FitVideo(double view_width,
                   double view_height,
                   int frame_width,
                   int frame_height,
                   double backing_scale = 1);
float FractionalPosition(double position,
                         double origin,
                         double extent,
                         double backing_scale = 1);

}  // namespace remote_desktop
