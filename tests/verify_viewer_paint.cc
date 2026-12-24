// GN target: //remote_desktop/tests:viewer_paint_test.
#include <dwmapi.h>

#include <array>
#include <initializer_list>
#include <iostream>
#include <vector>

#include "base/command_line.h"
#include "remote_desktop/viewer/win/d2d_renderer.h"
#include "remote_desktop/viewer/win/viewer_paint.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
constexpr RECT kClient{0, 0, 64, 48};
constexpr RECT kLandscape{0, 8, 64, 40};
constexpr RECT kPortrait{20, 0, 44, 48};
constexpr COLORREF kRed = RGB(255, 0, 0);
constexpr COLORREF kBlue = RGB(0, 0, 255);

void Draw(HDC dc, const RECT& dirty, const RECT& video, bool swap = false) {
  // Two rows, four pixels per row, two extra pixels of stride padding.
  DWORD top = swap ? 0x000000ff : 0x00ff0000;
  DWORD bottom = swap ? 0x00ff0000 : 0x000000ff;
  DWORD pixels[] = {top,    top,    top,    top,    0, 0,
                    bottom, bottom, bottom, bottom, 0, 0};
  PaintViewerFrame(dc, dirty, video, pixels, 4, 2, 24);
}

struct Replay {
  HDC dc;
  int frames = 0;
  bool flashed = false;
};

int CALLBACK CheckRecord(HDC,
                         HANDLETABLE* handles,
                         const ENHMETARECORD* record,
                         int count,
                         LPARAM param) {
  auto& replay = *reinterpret_cast<Replay*>(param);
  if (!PlayEnhMetaFileRecord(replay.dc, handles, record, count)) {
    return 0;
  }
  if (record->iType == EMR_STRETCHDIBITS) {
    ++replay.frames;
  }
  if (GetPixel(replay.dc, 32, 16) == RGB(0, 0, 0)) {
    replay.flashed = true;
  }
  return 1;
}

bool Sequence(HDC reference, HDC target, bool clear_first) {
  // Replaying each GDI command catches a temporary black image even when
  // the final frame is correct. The old clear-then-draw order is the control.
  HDC record = CreateEnhMetaFileW(reference, nullptr, nullptr, nullptr);
  if (!record) {
    return false;
  }
  for (int i = 0; i < 120; ++i) {
    if (clear_first) {
      FillRect(record, &kClient,
               static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }
    Draw(record, kClient, kLandscape, (i % 2) != 0);
  }
  HENHMETAFILE commands = CloseEnhMetaFile(record);
  if (!commands) {
    return false;
  }
  Draw(target, kClient, kLandscape);
  Replay replay{target};
  BOOL ok = EnumEnhMetaFile(nullptr, commands, CheckRecord, &replay, nullptr);
  DeleteEnhMetaFile(commands);
  std::cout << (clear_first ? "clear_then_draw" : "viewer")
            << " frames=" << replay.frames
            << " intermediate_black=" << replay.flashed << '\n';
  return ok && replay.frames == 120 && replay.flashed == clear_first &&
         GetPixel(target, 32, 16) == kBlue;
}

bool Geometry(HDC dc) {
  for (RECT video : {kLandscape, kPortrait, kClient}) {
    Draw(dc, kClient, video);
    for (int y = 0; y < kClient.bottom; ++y) {
      for (int x = 0; x < kClient.right; ++x) {
        COLORREF expected = RGB(0, 0, 0);
        if (PtInRect(&video, {x, y})) {
          expected = y < (video.top + video.bottom) / 2 ? kRed : kBlue;
        }
        if (GetPixel(dc, x, y) != expected) {
          return false;
        }
      }
    }
  }
  RECT dirty{9, 2, 49, 20};
  int saved = SaveDC(dc);
  IntersectClipRect(dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
  Draw(dc, dirty, kLandscape, true);
  RestoreDC(dc, saved);
  return GetPixel(dc, 10, 5) == RGB(0, 0, 0) && GetPixel(dc, 10, 12) == kBlue &&
         GetPixel(dc, 8, 12) == kRed && GetPixel(dc, 10, 21) == kRed;
}
bool Downscale(HDC dc) {
  // One-pixel red and blue strokes at roughly the 3360-to-1556 desktop scale.
  constexpr int width = 96, height = 60;
  constexpr RECT video{5, 4, 49, 31};
  std::array<DWORD, width * height> pixels;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      pixels[y * width + x] = (x + y) % 2 ? 0x00ff0000 : 0x000000ff;
    }
  }
  PaintViewerFrame(dc, kClient, video, pixels.data(), width, height, width * 4);
  int blended = 0, total = 0;
  for (int y = video.top + 1; y < video.bottom - 1; ++y) {
    for (int x = video.left + 1; x < video.right - 1; ++x) {
      const COLORREF color = GetPixel(dc, x, y);
      if (GetRValue(color) > 32 && GetBValue(color) > 32 &&
          GetGValue(color) < 8) {
        ++blended;
      }
      ++total;
    }
  }
  std::cout << "downscale blended=" << blended << "/" << total << '\n';
  return blended >= total * 9 / 10;
}
// Requires a GPU and an interactive Windows desktop.
bool HardwarePaint() {
  HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC",
                              L"wRD Viewer paint test", WS_POPUP | WS_VISIBLE,
                              10, 10, 64, 48, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
  if (!hwnd) {
    return false;
  }
  HDC dc = GetDC(hwnd);
  // Alpha is unused. The last two pixels of each scanline are stride padding.
  std::array<DWORD, 6 * 2> pixels = {0xff0000, 0xff0000, 0xff0000, 0xff0000,
                                     0,        0,        0x0000ff, 0x0000ff,
                                     0x0000ff, 0x0000ff, 0,        0};
  bool ok = false;
  {
    remote_desktop::D2dRenderer renderer;
    HRESULT hr = renderer.Paint(hwnd, kLandscape, pixels.data(), 4, 2, 24, 1);
    // Use a native-size repaint after resizing. This also reuses the uploaded
    // bitmap.
    RECT native{3, 4, 7, 6};
    if (hr == S_OK &&
        SetWindowPos(hwnd, nullptr, 0, 0, 80, 60,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER)) {
      hr = renderer.Paint(hwnd, native, pixels.data(), 4, 2, 24, 1);
    }
    ok = hr == S_OK && SUCCEEDED(DwmFlush()) && GetPixel(dc, 4, 4) == kRed &&
         GetPixel(dc, 4, 5) == kBlue && GetPixel(dc, 8, 4) == RGB(0, 0, 0);
    pixels[1] = 0x0000ff;
    hr = renderer.Paint(hwnd, native, pixels.data(), 4, 2, 24, 2);
    ok = ok && hr == S_OK && SUCCEEDED(DwmFlush()) &&
         GetPixel(dc, 4, 4) == kBlue;

    // Above the hardware texture limit, with a valid CPU buffer for GDI.
    constexpr int width = 65536;
    std::vector<DWORD> wide(width, 0xff0000);
    hr = renderer.Paint(hwnd, kLandscape, wide.data(), width, 1, width * 4, 3);
    ok = ok && FAILED(hr);
  }
  Draw(dc, kClient, kLandscape);
  ok = ok && GdiFlush() && GetPixel(dc, 32, 16) == kRed;
  ReleaseDC(hwnd, dc);
  DestroyWindow(hwnd);
  std::cout << "hardware resize, BGRA, upload and GDI takeover: "
            << (ok ? "PASS" : "FAIL") << '\n';
  return ok;
}
}  // namespace

TEST(WindowsPaintTest, RendererAndGeometry) {
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("hardware")) {
    EXPECT_TRUE(HardwarePaint());
    return;
  }
  HDC screen = GetDC(nullptr);
  HDC target = CreateCompatibleDC(screen);
  HBITMAP bitmap =
      CreateCompatibleBitmap(screen, kClient.right, kClient.bottom);
  if (!screen || !target || !bitmap) {
    FAIL() << "Could not initialize paint target";
  }
  HGDIOBJ previous = SelectObject(target, bitmap);
  bool ok = Sequence(screen, target, true) && Sequence(screen, target, false) &&
            Geometry(target) && Downscale(target);
  SelectObject(target, previous);
  DeleteObject(bitmap);
  DeleteDC(target);
  ReleaseDC(nullptr, screen);
  std::cout << (ok ? "PASS\n" : "FAIL\n");
  EXPECT_TRUE(ok);
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
