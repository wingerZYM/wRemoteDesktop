#include <epoxy/gl.h>
#include <gtk/gtk.h>

#include <array>
#include <cmath>

#include "base/compiler_specific.h"
#include "base/logging.h"
#include "remote_desktop/viewer/linux/gl_frame.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
using Pixel = std::array<uint8_t, 4>;

// libepoxy dispatches the readback through an external GL function pointer.
DISABLE_CFI_ICALL Pixel ReadPixel(int x, int y) {
  Pixel pixel{};
  glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  return pixel;
}
// Seed an error on this same GTK context before the renderer takes over.
DISABLE_CFI_ICALL void SetStaleError() {
  glEnable(GL_INVALID_ENUM);
}
}  // namespace

TEST(GtkPaintTest, ScalingLetterboxAndRecovery) {
  if (!gtk_init_check(nullptr, nullptr)) {
    LOG(ERROR) << "This test needs a GTK display.";
    FAIL();
  }
  GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  auto* area = GTK_GL_AREA(gtk_gl_area_new());
  gtk_gl_area_set_required_version(area, 3, 2);
  gtk_widget_set_size_request(GTK_WIDGET(area), 64, 64);
  gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(area));
  gtk_widget_show_all(window);
  gtk_gl_area_make_current(area);
  if (const auto* error = gtk_gl_area_get_error(area)) {
    LOG(ERROR) << "GtkGLArea: " << error->message;
    FAIL();
  }
  gtk_gl_area_attach_buffers(area);
  constexpr int kSize = 32;
  constexpr int kPitch = kSize + 3;
  std::array<Pixel, kPitch * kSize> frame;
  frame.fill({0, 255, 0, 255});
  for (int y = 0; y < kSize; ++y) {
    for (int x = 0; x < kSize; ++x) {
      auto& bgra = frame[y * kPitch + x];
      bgra = {};
      bgra[y < kSize / 2 ? 2 : 0] = (x % 2) * 255;
    }
  }

  SetStaleError();
  remote_desktop::GlFrame renderer;
  auto paint = [&](int extent, int serial) {
    EXPECT_TRUE(renderer.Paint(frame.front().data(), kSize, kSize,
                               kPitch * sizeof(Pixel), serial,
                               {8, 6, double(extent), double(extent)}, 1, 64));
  };
  // Check letterboxing, padded stride and BGRA.
  // Switch mip levels in both directions on the very same uploaded frame.
  for (int extent : {16, 4, 16}) {
    paint(extent, 1);
    auto top = ReadPixel(9, 64 - 6 - 1);
    auto bottom = ReadPixel(9, 64 - 6 - extent);
    EXPECT_TRUE(std::abs(top[0] - 128) <= 1 && top[1] == 0 && top[2] == 0);
    EXPECT_TRUE(std::abs(bottom[2] - 128) <= 1 && bottom[0] == 0 &&
                bottom[1] == 0);
    EXPECT_TRUE(ReadPixel(0, 0) == (Pixel{0, 0, 0, 255}));
  }
  paint(32, 1);
  EXPECT_TRUE(ReadPixel(9, 57) == (Pixel{255, 0, 0, 255}));
  EXPECT_TRUE(ReadPixel(10, 26) == (Pixel{0, 0, 0, 255}));
  EXPECT_TRUE(ReadPixel(9, 26) == (Pixel{0, 0, 255, 255}));
  paint(48, 1);  // Halfway between the first two texels, with edge clamping.
  const auto enlarged = ReadPixel(9, 57);
  EXPECT_TRUE(std::abs(enlarged[0] - 143) <= 1 && enlarged[1] == 0 &&
              enlarged[2] == 0 && enlarged[3] == 255);
  EXPECT_TRUE(ReadPixel(0, 0) == (Pixel{0, 0, 0, 255}));
  frame.fill({0, 255, 0, 0});
  paint(4, 2);
  EXPECT_TRUE(ReadPixel(9, 56) == (Pixel{0, 255, 0, 255}));
  renderer.Release();
  gtk_widget_destroy(window);
}
