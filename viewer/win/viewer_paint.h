#ifndef REMOTE_DESKTOP_VIEWER_VIEWER_PAINT_H_
#define REMOTE_DESKTOP_VIEWER_VIEWER_PAINT_H_

#include <windows.h>

// The destination DC is clipped to the update region by BeginPaint.
inline void PaintViewerFrame(HDC dc,
                             const RECT& dirty,
                             const RECT& video,
                             const void* pixels,
                             int width,
                             int height,
                             int stride,
                             bool halftone = true) {
  auto black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  RECT picture{};
  if (!pixels || !IntersectRect(&picture, &dirty, &video)) {
    FillRect(dc, &dirty, black);
    return;
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = stride / 4;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  const int dest_width = video.right - video.left;
  const int dest_height = video.bottom - video.top;
  int saved_dc = 0;
  if (halftone && (dest_width < width || dest_height < height)) {
    // The default AND stretch mode darkens text and colored edges on reduction.
    saved_dc = SaveDC(dc);
    if (saved_dc && SetStretchBltMode(dc, HALFTONE)) {
      SetBrushOrgEx(dc, video.left, video.top, nullptr);
    }
  }
  StretchDIBits(dc, video.left, video.top, dest_width, dest_height, 0, 0, width,
                height, pixels, &info, DIB_RGB_COLORS, SRCCOPY);
  if (saved_dc) {
    RestoreDC(dc, saved_dc);
  }

  // Only the margins need a background. Never clear the live picture between
  // frames, even when resizing changes the position of the letterbox bars.
  const RECT margins[] = {
      {dirty.left, dirty.top, dirty.right, picture.top},
      {dirty.left, picture.bottom, dirty.right, dirty.bottom},
      {dirty.left, picture.top, picture.left, picture.bottom},
      {picture.right, picture.top, dirty.right, picture.bottom},
  };
  for (const RECT& margin : margins) {
    if (!IsRectEmpty(&margin)) {
      FillRect(dc, &margin, black);
    }
  }
}

#endif  // REMOTE_DESKTOP_VIEWER_VIEWER_PAINT_H_
