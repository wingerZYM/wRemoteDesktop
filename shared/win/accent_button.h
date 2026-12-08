#pragma once

#include <windows.h>
#include <commctrl.h>

namespace remote_desktop {

// Keep the standard button, its accessible action and keyboard handling.
// Disabled and high-contrast buttons use the current Windows theme.
inline bool DrawAccentButton(HWND dialog, LPARAM notification, int id,
                             bool destructive) {
  auto* draw = reinterpret_cast<NMCUSTOMDRAW*>(notification);
  if (!draw || draw->hdr.idFrom != static_cast<UINT_PTR>(id) ||
      draw->hdr.code != NM_CUSTOMDRAW || draw->dwDrawStage != CDDS_PREPAINT ||
      !IsWindowEnabled(draw->hdr.hwndFrom))
    return false;
  HIGHCONTRASTW contrast{sizeof(contrast)};
  if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) ||
      (contrast.dwFlags & HCF_HIGHCONTRASTON))
    return false;
  const bool pressed = (draw->uItemState & CDIS_SELECTED) != 0;
  const COLORREF fill = destructive
      ? (pressed ? RGB(128, 41, 37) : RGB(168, 60, 55))
      : (pressed ? RGB(5, 68, 72) : RGB(7, 91, 96));
  int saved = SaveDC(draw->hdc);
  if (!saved)
    return false;
  SelectObject(draw->hdc, GetStockObject(DC_BRUSH));
  SelectObject(draw->hdc, GetStockObject(NULL_PEN));
  SetDCBrushColor(draw->hdc, fill);
  auto rect = draw->rc;
  RoundRect(draw->hdc, rect.left, rect.top, rect.right, rect.bottom, 8, 8);
  SetTextColor(draw->hdc, RGB(255, 255, 255));
  SetBkMode(draw->hdc, TRANSPARENT);
  wchar_t text[128]{};
  GetWindowTextW(draw->hdr.hwndFrom, text, 128);
  DrawTextW(draw->hdc, text, -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  if (draw->uItemState & CDIS_FOCUS) {
    InflateRect(&rect, -3, -3);
    DrawFocusRect(draw->hdc, &rect);
  }
  RestoreDC(draw->hdc, saved);
  SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
  return true;
}

}  // namespace remote_desktop
