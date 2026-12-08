#pragma once

#include <windows.h>

#include "base/win/scoped_gdi_object.h"

namespace remote_desktop {

// Visual layout of the Windows Host dialog. All actions remain ordinary
// dialog controls so keyboard navigation and local-input checks stay intact.
class HostLauncherView {
 public:
  HostLauncherView();
  ~HostLauncherView();
  void Init(HWND window);
  void UpdateFonts(UINT dpi);
  void Layout(bool expanded, bool show_note);
  void RefreshLabels();
  void OpenSettings();
  HMENU menu() const { return menu_; }
  void Paint(HDC dc);
  bool DrawButton(const DRAWITEMSTRUCT& item);
  HBRUSH ControlColor(HDC dc, HWND child) const;
  bool IsCaption(POINT screen) const;

 private:
  int Px(int dips) const;
  HWND window_ = nullptr;
  HMENU menu_ = nullptr;
  HICON icon_ = nullptr;
  HWND tooltip_ = nullptr;
  UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
  base::win::ScopedGDIObject<HFONT> body_, label_, small_, digits_;
};
}  // namespace remote_desktop
