#include "remote_desktop/app/win/host_launcher_view.h"

#include <commctrl.h>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/win/app_ids.h"

namespace remote_desktop {
namespace {
using l10n::Id;
using l10n::Wide;

constexpr int kWidth = 482;
constexpr int kHeader = 36;
constexpr int kFooterTop = 160;
constexpr COLORREF kPaper = RGB(255, 255, 255), kTint = RGB(246, 249, 248),
                   kLine = RGB(224, 234, 231), kInk = RGB(20, 46, 48),
                   kTeal = RGB(7, 91, 96), kMuted = RGB(80, 103, 100);

bool HighContrast() {
  HIGHCONTRASTW mode{sizeof(mode)};
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(mode), &mode, 0) &&
         (mode.dwFlags & HCF_HIGHCONTRASTON);
}

void Fill(HDC dc, RECT rect, COLORREF color) {
  SetDCBrushColor(dc, color);
  FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

HFONT Font(int height, int weight, const wchar_t* family, int width = 0) {
  return CreateFontW(-height, width, 0, 0, weight, FALSE, FALSE, FALSE,
                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                     CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
}
}  // namespace

HostLauncherView::HostLauncherView() = default;

HostLauncherView::~HostLauncherView() {
  if (menu_) {
    DestroyMenu(menu_);
  }
}

int HostLauncherView::Px(int dips) const {
  return MulDiv(dips, dpi_, USER_DEFAULT_SCREEN_DPI);
}

void HostLauncherView::Init(HWND window) {
  window_ = window;
  // This small launcher has several child controls. Composite their paints so
  // resizing the options area never exposes a half-updated layout. Do not use
  // this style on the video window, which has its own accelerated renderer.
  SetWindowLongPtrW(window, GWL_EXSTYLE,
                    GetWindowLongPtrW(window, GWL_EXSTYLE) | WS_EX_COMPOSITED);
  // RC's CAPTION directive adds WS_CAPTION. Retain the system menu and
  // minimize behavior while letting the dialog paint its own header.
  SetWindowLongPtrW(window, GWL_STYLE,
                    GetWindowLongPtrW(window, GWL_STYLE) & ~WS_CAPTION);
  SetWindowPos(window, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                   SWP_FRAMECHANGED);
  menu_ = LoadMenuW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDR_APP_MENU));
  icon_ = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_LAUNCHER));
  UpdateFonts(GetDpiForWindow(window));
  tooltip_ =
      CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                      WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0,
                      window, nullptr, GetModuleHandleW(nullptr), nullptr);
  TOOLINFOW tip{sizeof(tip)};
  tip.hwnd = window;
  tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
  tip.uId = reinterpret_cast<UINT_PTR>(GetDlgItem(window, IDC_RESTART_ADMIN));
  tip.lpszText = const_cast<wchar_t*>(Wide(Id::kElevationNote));
  SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, Px(310));
  SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
}

void HostLauncherView::UpdateFonts(UINT dpi) {
  dpi_ = dpi;
  body_.reset(Font(Px(12), FW_NORMAL, L"Microsoft YaHei UI"));
  label_.reset(Font(Px(13), FW_SEMIBOLD, L"Microsoft YaHei UI"));
  small_.reset(Font(Px(11), FW_NORMAL, L"Segoe UI"));
  digits_.reset(Font(Px(27), FW_SEMIBOLD, L"Consolas", Px(14)));
  for (int id :
       {IDC_INTRO, IDC_INVITATION, IDC_STATUS, IDC_TOGETHER, IDC_SHARE_AUDIO, IDC_ADMIN_NOTE}) {
    HFONT font = id == IDC_INVITATION ? digits_.get()
                 : id == IDC_INTRO    ? label_.get()
                                      : body_.get();
    SendDlgItemMessageW(window_, id, WM_SETFONT, reinterpret_cast<WPARAM>(font),
                        TRUE);
  }
}

void HostLauncherView::Layout(bool expanded, bool show_note) {
  const int height = expanded ? (show_note ? 336 : 296) : 200;
  SetWindowPos(window_, nullptr, 0, 0, Px(kWidth), Px(height),
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
  auto place = [&](int id, int x, int y, int w, int h, bool visible = true) {
    SetWindowPos(GetDlgItem(window_, id), nullptr, Px(x), Px(y),
                 Px(x + w) - Px(x), Px(y + h) - Px(y),
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW |
                     (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
  };
  place(IDC_SETTINGS, 380, 1, 45, 34);
  place(IDC_MINIMIZE, 425, 1, 25, 34);
  place(IDC_CLOSE_HOST, 450, 1, 31, 34);
  place(IDC_INTRO, 17, 48, 235, 29);
  place(IDC_RENEW, 325, 48, 140, 29);
  place(IDC_INVITATION, 17, 80, 286, 35);
  const int copy_width =
      l10n::EffectiveLanguage() == l10n::Language::kEnglish ? 100 : 91;
  place(IDC_PRIMARY, 465 - copy_width, 81, copy_width, 32);
  place(IDC_STATUS, 30, 128, 435, 31);
  place(IDC_OPTIONS, 17, 165, 170, 29);
  place(IDC_SEND_FILE, 244, 165, 221, 29);
  place(IDC_TOGETHER, 20, 197, 430, 26, expanded);
  place(IDC_SHARE_AUDIO, 20, 225, 430, 26, expanded);
  place(IDC_RESTART_ADMIN, 17, 253, 230, 28, expanded);
  place(IDC_ADMIN_NOTE, 17, 286, 447, 44, expanded && show_note);
  SendDlgItemMessageW(window_, IDC_INVITATION, EM_SETMARGINS,
                      EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
  auto region =
      CreateRoundRectRgn(0, 0, Px(kWidth) + 1, Px(height) + 1, Px(14), Px(14));
  if (region && !SetWindowRgn(window_, region, FALSE)) {
    DeleteObject(region);
  }
  // Resize, move and show/hide controls without intermediate paints. Present
  // the complete layout together, including the newly exposed options area.
  RedrawWindow(window_, nullptr, nullptr,
               RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void HostLauncherView::RefreshLabels() {
  SetDlgItemTextW(window_, IDC_SETTINGS, Wide(Id::kAppMenu));
  SetDlgItemTextW(window_, IDC_MINIMIZE, Wide(Id::kMinimizeWindow));
  SetDlgItemTextW(window_, IDC_CLOSE_HOST, Wide(Id::kCloseWindow));
  TOOLINFOW tip{sizeof(tip)};
  tip.hwnd = window_;
  tip.uFlags = TTF_IDISHWND;
  tip.uId = reinterpret_cast<UINT_PTR>(GetDlgItem(window_, IDC_RESTART_ADMIN));
  tip.lpszText = const_cast<wchar_t*>(Wide(Id::kElevationNote));
  SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tip));
  InvalidateRect(window_, nullptr, TRUE);
}

void HostLauncherView::OpenSettings() {
  RECT r;
  GetWindowRect(GetDlgItem(window_, IDC_SETTINGS), &r);
  TrackPopupMenuEx(GetSubMenu(menu_, 0), TPM_RIGHTALIGN | TPM_TOPALIGN, r.right,
                   r.bottom, window_, nullptr);
}

bool HostLauncherView::IsCaption(POINT screen) const {
  ScreenToClient(window_, &screen);
  return screen.y >= 0 && screen.y < Px(kHeader) &&
         ChildWindowFromPointEx(window_, screen, CWP_SKIPINVISIBLE) == window_;
}

void HostLauncherView::Paint(HDC dc) {
  const int saved = SaveDC(dc);
  RECT r;
  GetClientRect(window_, &r);
  const bool contrast = HighContrast();
  const auto paper = contrast ? GetSysColor(COLOR_WINDOW) : kPaper;
  const auto tint = contrast ? GetSysColor(COLOR_WINDOW) : kTint;
  const auto line = contrast ? GetSysColor(COLOR_WINDOWTEXT) : kLine;
  Fill(dc, r, paper);
  Fill(dc, {0, 0, r.right, Px(kHeader)}, tint);
  Fill(dc, {0, Px(kFooterTop), r.right, r.bottom}, tint);
  for (int y : {kHeader - 1, kFooterTop}) {
    Fill(dc, {0, Px(y), r.right, Px(y) + 1}, line);
  }

  SelectObject(dc, GetStockObject(NULL_BRUSH));
  SelectObject(dc, GetStockObject(DC_PEN));
  SetDCPenColor(dc, contrast ? line : RGB(206, 220, 216));
  RoundRect(dc, 0, 0, r.right, r.bottom, Px(14), Px(14));
  DrawIconEx(dc, Px(13), Px(9), icon_, Px(18), Px(18), 0, nullptr, DI_NORMAL);
  SetBkMode(dc, TRANSPARENT);
  SelectObject(dc, label_.get());
  SetTextColor(dc, contrast ? GetSysColor(COLOR_WINDOWTEXT) : kInk);
  RECT title{Px(39), 0, Px(340), Px(kHeader)};
  const int flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
  const wchar_t* role = Wide(Id::kHostCaption);
  DrawTextW(dc, role, -1, &title, flags);
  RECT measured{};
  DrawTextW(dc, role, -1, &measured, DT_CALCRECT | DT_SINGLELINE);
  title.left += measured.right + Px(7);
  SelectObject(dc, small_.get());
  SetTextColor(dc, contrast ? GetSysColor(COLOR_WINDOWTEXT) : kMuted);
  DrawTextW(dc, L"v" WRD_DISPLAY_VERSION, -1, &title, flags);

  SelectObject(dc, GetStockObject(DC_BRUSH));
  SelectObject(dc, GetStockObject(NULL_PEN));
  SetDCBrushColor(dc, contrast ? GetSysColor(COLOR_WINDOWTEXT) : kTeal);
  Ellipse(dc, Px(16), Px(135), Px(23), Px(142));
  RestoreDC(dc, saved);
}

HBRUSH HostLauncherView::ControlColor(HDC dc, HWND child) const {
  const int id = GetDlgCtrlID(child);
  const bool footer = id == IDC_TOGETHER || id == IDC_SHARE_AUDIO || id == IDC_ADMIN_NOTE;
  const bool contrast = HighContrast();
  const auto bg = contrast ? GetSysColor(COLOR_WINDOW)
                  : footer ? kTint
                           : kPaper;
  const auto fg = id == IDC_INVITATION ? kTeal
                  : (id == IDC_TOGETHER || id == IDC_SHARE_AUDIO) ? kInk
                                       : kMuted;
  SetTextColor(dc, !IsWindowEnabled(child) ? GetSysColor(COLOR_GRAYTEXT)
                   : contrast              ? GetSysColor(COLOR_WINDOWTEXT)
                                           : fg);
  SetBkColor(dc, bg);
  SetDCBrushColor(dc, bg);
  return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}

bool HostLauncherView::DrawButton(const DRAWITEMSTRUCT& item) {
  if (item.CtlType != ODT_BUTTON) {
    return false;
  }
  const int id = item.CtlID;
  const bool primary = id == IDC_PRIMARY;
  const bool header =
      id == IDC_SETTINGS || id == IDC_MINIMIZE || id == IDC_CLOSE_HOST;
  const bool footer =
      id == IDC_SEND_FILE || id == IDC_RESTART_ADMIN || id == IDC_OPTIONS;
  const bool disabled = item.itemState & ODS_DISABLED;
  const bool pressed = item.itemState & ODS_SELECTED;
  const bool contrast = HighContrast();
  HDC dc = item.hDC;
  int saved = SaveDC(dc);
  RECT r = item.rcItem;
  const auto bg = contrast           ? GetSysColor(COLOR_WINDOW)
                  : header || footer ? kTint
                                     : kPaper;
  Fill(dc, r, bg);
  COLORREF fg = disabled                      ? RGB(105, 136, 134)
                : id == IDC_OPTIONS || header ? kMuted
                                              : kTeal;
  if (contrast) {
    fg = GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT);
  }
  if (primary) {
    SelectObject(dc, GetStockObject(NULL_PEN));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(
        dc, contrast   ? GetSysColor(disabled ? COLOR_BTNFACE : COLOR_HIGHLIGHT)
            : disabled ? RGB(218, 230, 228)
            : pressed  ? RGB(5, 68, 72)
                       : kTeal);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, Px(12), Px(12));
    if (!disabled) {
      fg = contrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(255, 255, 255);
    }
  } else if (pressed) {
    Fill(dc, r, contrast ? GetSysColor(COLOR_HIGHLIGHT) : RGB(220, 235, 232));
    if (contrast) {
      fg = GetSysColor(COLOR_HIGHLIGHTTEXT);
    }
  }
  wchar_t text[256]{};
  GetWindowTextW(item.hwndItem, text, 256);
  const wchar_t* caption = id == IDC_MINIMIZE     ? L"−"
                           : id == IDC_CLOSE_HOST ? L"×"
                                                  : text;
  SelectObject(dc, (header || id == IDC_OPTIONS) ? body_.get() : label_.get());
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, fg);
  const UINT align = id == IDC_RENEW || id == IDC_SEND_FILE         ? DT_RIGHT
                     : id == IDC_OPTIONS || id == IDC_RESTART_ADMIN ? DT_LEFT
                                                                    : DT_CENTER;
  DrawTextW(dc, caption, -1, &r,
            align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  if ((item.itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS) {
    InflateRect(&r, -1, -1);
    DrawFocusRect(dc, &r);
  }
  RestoreDC(dc, saved);
  return true;
}
}  // namespace remote_desktop
