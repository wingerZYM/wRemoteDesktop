#pragma once

#include <cstdint>

#include "remote_desktop/viewer/viewport.h"

namespace remote_desktop {

// All methods run with the owning GtkGLArea context current.
class GlFrame {
 public:
  bool Paint(const uint8_t* pixels,
             int width,
             int height,
             int stride,
             uint64_t serial,
             VideoRect rect,
             int scale,
             int canvas_height);
  void Release();

 private:
  unsigned program_ = 0;
  unsigned vao_ = 0;
  unsigned texture_ = 0;
  int level_uniform_ = -1;
  int footprint_uniform_ = -1;
  int width_ = 0;
  int height_ = 0;
  int levels_ = 0;
  uint64_t uploaded_ = 0;
};

}  // namespace remote_desktop
