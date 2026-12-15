#pragma once

#include <windows.h>

#include "base/win/scoped_gdi_object.h"
#include "remote_desktop/app/l10n/language.h"

namespace remote_desktop {

// Both roles use the same frame. Keep edits, buttons and their accessible
// names native, including the Host's local-input checks.
class LauncherView {
 public:
  enum class Page { kHome, kCode, kRequest, kSharing, kConnecting, kHelping };

  LauncherView();
  ~LauncherView();
  void Init(HWND window, bool host, const RECT* previous);
  void ChangeDpi(UINT dpi, const RECT& bounds);
  void RefreshLabels();
  void Update(Page page, l10n::Id status, bool expanded, bool show_note);
  void OpenSettings();
  HMENU menu() const { return menu_; }
  bool IsCaption(POINT screen) const;
  void Paint(HDC dc) const;
  bool DrawButton(const DRAWITEMSTRUCT& item) const;
  HBRUSH ControlColor(HDC dc, HWND control) const;
  void FocusChanged(bool focused);

 private:
  static constexpr int kWidth = 800;
  static constexpr int kHeight = 484;
  static constexpr int kHeader = 58;
  static constexpr int kFooter = 56;
  int Px(int dips) const;
  void UpdateFonts();
  void Layout();
  void Place(int id, int x, int y, int w, int h, bool visible = true);
  void LayoutHome();
  void LayoutHost();
  void LayoutViewer();
  void RefreshState();
  void PositionState();
  int Height() const;
  bool ShowNotice() const;
  HWND window_ = nullptr;
  HWND tooltip_ = nullptr;
  HMENU menu_ = nullptr;
  ULONG_PTR graphics_token_ = 0;
  UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
  Page page_ = Page::kHome;
  l10n::Id status_ = l10n::Id::kEmpty;
  bool is_host_ = false;
  bool expanded_ = false;
  bool show_note_ = false;
  bool input_focused_ = false;
  int state_left_ = 0;
  base::win::ScopedGDIObject<HFONT> brand_, heading_, title_, body_, label_,
      small_, hint_, digits_;
};

}  // namespace remote_desktop
