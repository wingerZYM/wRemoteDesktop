#include <shobjidl.h>
#include <windows.h>

#include <commctrl.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "base/compiler_specific.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/win/scoped_com_initializer.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/support/ui.h"
#include "remote_desktop/shared/win/resource_ids.h"

namespace remote_desktop::support {
namespace {
using l10n::Id;
using l10n::Wide;
constexpr wchar_t kClass[] = L"wRD.Support";
constexpr int kText = 10, kCopy = 11, kSave = 12, kClose = 13, kLicense = 14,
              kProject = 15, kRelease = 16, kCombo = 17, kSearch = 18,
              kFind = 19, kSession = 20, kEvents = 21, kStatus = 22, kIcon = 23,
              kName = 24, kTagline = 25, kPlatform = 26, kCopyright = 27,
              kLicenseText = 28, kNav2 = 30, kNav3 = 31, kMore = 32,
              kBasic = 33, kHeadline = 34, kSubhead = 35, kDuration = 36,
              kGroup = 37, kPrivacy = 38, kHint = 39, kDesc = 40, kBack = 44,
              kFacts = 100;
struct Window;
struct Registry {
  std::mutex lock;
  std::vector<std::unique_ptr<Window>> windows;
  std::set<HWND> closing;
};
Registry& Windows() {
  static base::NoDestructor<Registry> r;
  return *r;
}
void Show(HWND owner, Page page);
void Url(HWND window, const char* url) {
  ShellExecuteW(window, L"open", base::UTF8ToWide(url).c_str(), nullptr,
                nullptr, SW_SHOWNORMAL);
}
void Clipboard(HWND window, const std::wstring& text) {
  if (!OpenClipboard(window)) {
    return;
  }
  HGLOBAL memory =
      GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
  if (memory) {
    void* data = GlobalLock(memory);
    if (data) {
      // SAFETY: GlobalAlloc above reserves exactly this many bytes.
      UNSAFE_BUFFERS(
          memcpy(data, text.c_str(), (text.size() + 1) * sizeof(wchar_t)));
      GlobalUnlock(memory);
      EmptyClipboard();
      if (!SetClipboardData(CF_UNICODETEXT, memory)) {
        GlobalFree(memory);
      }
    } else {
      GlobalFree(memory);
    }
  }
  CloseClipboard();
}
// Each support window owns an STA message loop. Native file pickers and large
// license documents therefore cannot stall the session's video/input loop.
struct Window {
  HWND owner;
  HICON icon;
  HICON brand_icon = nullptr;
  Page page;
  int selected = 0;
  Id status_message = Id::kOfflineAvailable;
  bool expanded = false;
  std::atomic<HWND> handle{nullptr};
  std::atomic<bool> stop{false}, finished{false};
  std::thread thread;
  HFONT font = nullptr, heading_font = nullptr, small_font = nullptr,
        version_font = nullptr;
  UINT dpi = 96;
  diagnostics::Snapshot snapshot;
  ConnectionView last_connection;
  diagnostics::Bundle bundle;
  std::unique_ptr<ExportJob> job;
  Microsoft::WRL::ComPtr<IFileSaveDialog> picker;
  l10n::Language language = l10n::EffectiveLanguage();
  std::string content;
  Window(HWND owner_value, Page page_value)
      : owner(owner_value), page(page_value) {
    if (page == Page::kDiagnostics) {
      snapshot = diagnostics::Read();
    }
    icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_WRD_APP));
  }
  ~Window() {
    if (thread.joinable()) {
      thread.join();
    }
    if (brand_icon) {
      DestroyIcon(brand_icon);
    }
  }
  HWND Child(int id) { return GetDlgItem(handle.load(), id); }
  int Px(int n) { return MulDiv(n, dpi, 96); }
  void Add(int id, const wchar_t* type, DWORD style) {
    HWND control = CreateWindowExW(
        type == std::wstring_view(L"EDIT") && id == kSearch ? WS_EX_CLIENTEDGE
                                                            : 0,
        type, L"", WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, handle.load(),
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
  }
  void Fonts() {
    if (brand_icon) {
      DestroyIcon(brand_icon);
    }
    brand_icon = nullptr;
    LoadIconWithScaleDown(GetModuleHandleW(nullptr),
                          MAKEINTRESOURCEW(IDI_WRD_APP), Px(56), Px(56),
                          &brand_icon);
    for (auto f : {heading_font, small_font, version_font}) {
      if (f) {
        DeleteObject(f);
      }
    }
    auto make = [&](int size, int weight) {
      return CreateFontW(-Px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                         L"Segoe UI");
    };
    heading_font = make(22, FW_MEDIUM);
    small_font = make(12, FW_NORMAL);
    version_font = make(14, FW_NORMAL);
    HFONT previous = font;
    font = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                       FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                       L"Segoe UI");
    for (int id = kText; id <= kFacts + 26; ++id) {
      SendMessageW(Child(id), WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    if (page == Page::kAbout) {
      for (int id : {kTagline, kPlatform, kLicenseText}) {
        SendMessageW(Child(id), WM_SETFONT,
                     reinterpret_cast<WPARAM>(small_font), TRUE);
      }
      SendMessageW(Child(kName), WM_SETFONT,
                   reinterpret_cast<WPARAM>(heading_font), TRUE);
      SendMessageW(Child(kText), WM_SETFONT,
                   reinterpret_cast<WPARAM>(version_font), TRUE);
    }
    if (page != Page::kAbout) {
      for (int id : {kSubhead, kDuration, kGroup, kPrivacy, kHint, kStatus,
                     kDesc, kDesc + 1, kDesc + 2, kText}) {
        SendMessageW(Child(id), WM_SETFONT,
                     reinterpret_cast<WPARAM>(small_font), TRUE);
      }
      for (int i = 0; i < 9; ++i) {
        SendMessageW(Child(kFacts + i * 3 + 2), WM_SETFONT,
                     reinterpret_cast<WPARAM>(small_font), TRUE);
      }
      SendMessageW(Child(kHeadline), WM_SETFONT,
                   reinterpret_cast<WPARAM>(version_font), TRUE);
    }
    if (previous) {
      DeleteObject(previous);
    }
  }
  bool HighContrast() const {
    HIGHCONTRASTW mode{sizeof(mode)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(mode), &mode, 0) &&
           (mode.dwFlags & HCF_HIGHCONTRASTON);
  }
  COLORREF AboutColor(int kind) const {
    if (HighContrast()) {
      return GetSysColor(kind == 0 || kind == 6 ? COLOR_WINDOW
                         : kind == 4            ? COLOR_HIGHLIGHT
                         : kind == 5            ? COLOR_HIGHLIGHTTEXT
                                                : COLOR_WINDOWTEXT);
    }
    constexpr std::array<COLORREF, 8> colors = {
        RGB(255, 255, 255), RGB(33, 60, 62),   RGB(98, 118, 121),
        RGB(220, 229, 227), RGB(18, 96, 102),  RGB(255, 255, 255),
        RGB(244, 248, 247), RGB(233, 242, 240)};
    return colors.at(kind);
  }
  void AboutFill(HDC dc, const RECT& r, int color) {
    SetDCBrushColor(dc, AboutColor(color));
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
  }
  void LayoutAbout(int width, int height) {
    auto move = [&](int id, int x, int y, int w, int h) {
      MoveWindow(Child(id), Px(x), Px(y), Px(w), Px(h), TRUE);
    };
    move(kIcon, 28, 24, 56, 56);
    move(kName, 100, 27, width - 128, 30);
    move(kTagline, 100, 64, width - 128, 20);
    HDC dc = GetDC(handle);
    auto old = SelectObject(dc, version_font);
    SIZE size{};
    std::wstring version = base::UTF8ToWide(AboutVersion());
    GetTextExtentPoint32W(dc, version.c_str(), static_cast<int>(version.size()),
                          &size);
    SelectObject(dc, old);
    ReleaseDC(handle, dc);
    int vw = MulDiv(size.cx, 96, dpi) + 2;
    move(kText, 28, 103, vw, 22);
    move(kPlatform, 28 + vw + 12, 106, width - 68 - vw, 20);
    move(kCopy, 28, 129, width - 56, 26);
    move(kCopyright, 28, 174, width - 56, 20);
    move(kLicenseText, 28, 199, width - 56, 42);
    move(kLicense, 28, 252, width - 56, 48);
    dc = GetDC(handle);
    old = SelectObject(dc, small_font);
    GetTextExtentPoint32W(dc, Wide(Id::kProjectHome),
                          lstrlenW(Wide(Id::kProjectHome)), &size);
    SelectObject(dc, old);
    ReleaseDC(handle, dc);
    int project_width = MulDiv(size.cx, 96, dpi) + 26;
    move(kProject, 28, 314, project_width, 26);
    move(kRelease, 28 + project_width + 20, 314, 128, 26);
    move(kClose, width - 76, height - 47, 56, 34);
    InvalidateRect(handle, nullptr, FALSE);
  }
  void DrawSupportButton(const DRAWITEMSTRUCT& item) {
    HDC dc = item.hDC;
    RECT r = item.rcItem;
    bool nav =
        item.CtlID == kCombo || item.CtlID == kNav2 || item.CtlID == kNav3;
    bool active = nav && (selected == (item.CtlID == kCombo  ? 0
                                       : item.CtlID == kNav2 ? 1
                                                             : 2));
    bool primary =
        page == Page::kDiagnostics ? item.CtlID == kSave : item.CtlID == kClose;
    bool link =
        item.CtlID == kCopy || item.CtlID == kMore || item.CtlID == kBack;
    AboutFill(dc, r, nav ? 6 : 0);
    if (primary || (!nav && !link) || active ||
        (item.itemState & ODS_SELECTED)) {
      auto brush = CreateSolidBrush(AboutColor(primary ? 4 : active ? 7 : 0));
      auto pen = CreatePen(PS_SOLID, 1,
                           AboutColor(primary  ? 4
                                      : active ? 7
                                               : 3));
      auto ob = SelectObject(dc, brush), op = SelectObject(dc, pen);
      RoundRect(dc, r.left, r.top, r.right, r.bottom, Px(6), Px(6));
      SelectObject(dc, ob);
      SelectObject(dc, op);
      DeleteObject(brush);
      DeleteObject(pen);
    }
    wchar_t caption[256]{};
    GetWindowTextW(item.hwndItem, caption, 256);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, AboutColor(primary ? 5 : link || active ? 4 : 1));
    auto old = SelectObject(dc, small_font);
    RECT text = r;
    if (nav) {
      text.left += Px(10);
      text.right -= Px(6);
      text.top += Px(9);
      text.bottom = text.top + Px(22);
    }
    DrawTextW(dc, caption, -1, &text,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX |
                  (link || nav ? DT_LEFT : DT_CENTER));
    if (nav) {
      const wchar_t* desc = item.CtlID == kCombo
                                ? L"wRemoteDesktop"
                                : Wide(item.CtlID == kNav2 ? Id::kThirdPartyHint
                                                           : Id::kRustNavHint);
      SetTextColor(dc, AboutColor(2));
      text.top += Px(24);
      text.bottom = text.top + Px(18);
      DrawTextW(dc, desc, -1, &text,
                DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(dc, old);
    if (item.itemState & ODS_FOCUS) {
      InflateRect(&r, -Px(3), -Px(3));
      DrawFocusRect(dc, &r);
    }
  }
  void DrawAboutItem(const DRAWITEMSTRUCT& item) {
    if (page != Page::kAbout) {
      DrawSupportButton(item);
      return;
    }
    HDC dc = item.hDC;
    RECT r = item.rcItem;
    AboutFill(dc, r, 0);
    if (item.CtlID == kIcon) {
      DrawIconEx(dc, 0, 0, brand_icon ? brand_icon : icon, Px(56), Px(56), 0,
                 nullptr, DI_NORMAL);
      return;
    }
    bool primary = item.CtlID == kClose, card = item.CtlID == kLicense;
    if (primary || card || (item.itemState & ODS_SELECTED)) {
      auto brush = CreateSolidBrush(AboutColor(primary ? 4 : 6));
      auto pen = CreatePen(PS_SOLID, 1, AboutColor(primary ? 4 : 3));
      auto ob = SelectObject(dc, brush), op = SelectObject(dc, pen);
      RoundRect(dc, r.left, r.top, r.right, r.bottom, Px(6), Px(6));
      SelectObject(dc, ob);
      SelectObject(dc, op);
      DeleteObject(brush);
      DeleteObject(pen);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, AboutColor(primary ? 5 : card ? 1 : 4));
    auto font_old = SelectObject(dc, small_font);
    wchar_t caption[256]{};
    GetWindowTextW(item.hwndItem, caption, 256);
    RECT text = r;
    text.left += Px(card ? 38 : item.CtlID == kCopy ? 22 : 0);
    text.right -= Px(card ? 32 : 0);
    DrawTextW(dc, caption, -1, &text,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX |
                  (primary ? DT_CENTER : DT_LEFT));
    auto pen =
        CreatePen(PS_SOLID, std::max(1, Px(1)), AboutColor(card ? 1 : 4));
    auto op = SelectObject(dc, pen);
    auto ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    int cy = (r.top + r.bottom) / 2;
    if (item.CtlID == kCopy) {
      Rectangle(dc, Px(1), cy - Px(7), Px(10), cy + Px(3));
      Rectangle(dc, Px(5), cy - Px(3), Px(14), cy + Px(7));
    } else if (card) {
      Rectangle(dc, Px(14), cy - Px(7), Px(24), cy + Px(7));
      for (int y : {-2, 2}) {
        MoveToEx(dc, Px(17), cy + Px(y), nullptr);
        LineTo(dc, Px(22), cy + Px(y));
      }
      MoveToEx(dc, r.right - Px(20), cy - Px(4), nullptr);
      LineTo(dc, r.right - Px(16), cy);
      LineTo(dc, r.right - Px(20), cy + Px(4));
    } else if (item.CtlID == kProject || item.CtlID == kRelease) {
      SIZE label{};
      GetTextExtentPoint32W(dc, caption, lstrlenW(caption), &label);
      int x = label.cx + Px(10);
      MoveToEx(dc, x, cy + Px(3), nullptr);
      LineTo(dc, x + Px(7), cy - Px(4));
      MoveToEx(dc, x + Px(1), cy - Px(4), nullptr);
      LineTo(dc, x + Px(7), cy - Px(4));
      LineTo(dc, x + Px(7), cy + Px(2));
    }
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
    SelectObject(dc, font_old);
    if (item.itemState & ODS_FOCUS) {
      InflateRect(&r, -Px(3), -Px(3));
      DrawFocusRect(dc, &r);
    }
  }

  void Layout() {
    RECT rect;
    GetClientRect(handle, &rect);
    int width = MulDiv(rect.right, 96, dpi),
        height = MulDiv(rect.bottom, 96, dpi);
    if (page == Page::kAbout) {
      LayoutAbout(width, height);
      return;
    }
    auto move = [&](int id, int x, int y, int w, int h) {
      MoveWindow(Child(id), Px(x), Px(y), Px(std::max(1, w)),
                 Px(std::max(1, h)), TRUE);
    };
    if (page == Page::kLicenses) {
      move(kBack, 12, 12, 142, 28);
      for (int i = 0; i < 3; ++i) {
        move(i == 0 ? kCombo : i == 1 ? kNav2 : kNav3, 8, 52 + i * 68, 150, 62);
      }
      move(kSearch, 182, 16, width - 278, 30);
      move(kFind, width - 88, 16, 72, 30);
      move(kHeadline, 182, 64, width - 198, 22);
      move(kSubhead, 182, 91, width - 198, 20);
      move(kText, 182, 125, width - 198, height - 197);
    } else if (page == Page::kConnection) {
      move(kHeadline, 24, 20, width - 200, 24);
      move(kDuration, width - 160, 22, 136, 22);
      move(kSubhead, 24, 50, width - 48, 28);
      for (int i = 0; i < 9; ++i) {
        int y = i < 4 ? 84 + i * 28 : 242 + (i - 4) * 42;
        move(kFacts + i * 3, 24, y, 126, 28);
        move(kFacts + i * 3 + 1, 164, y, width - 188, 21);
        move(kFacts + i * 3 + 2, 164, y + 22, width - 188, 17);
        ShowWindow(Child(kFacts + i * 3 + 2), i < 4 ? SW_HIDE : SW_SHOW);
      }
      move(kGroup, 24, 208, width - 48, 24);
      move(kMore, 24, 462, width - 48, 28);
      move(kText, 24, 500, width - 48, height - 572);
    } else {
      move(kHeadline, 24, 20, width - 48, 24);
      move(kSubhead, 24, 48, width - 48, 32);
      for (int i = 0; i < 3; ++i) {
        move(i == 0   ? kBasic
             : i == 1 ? kSession
                      : kEvents,
             24, 90 + i * 60, width - 48, 25);
        move(kDesc + i, 50, 119 + i * 60, width - 74, 30);
      }
      move(kPrivacy, 36, 288, width - 72, 58);
      move(kMore, 24, 365, width - 48, 28);
      move(kHint, 24, 402, width - 48, 36);
      move(kText, 24, 446, width - 48, height - 518);
    }
    if (page != Page::kLicenses) {
      ShowWindow(Child(kText), expanded ? SW_SHOW : SW_HIDE);
      ShowWindow(Child(kHint), expanded ? SW_SHOW : SW_HIDE);
    }
    auto measured = [&](int id) {
      int n = GetWindowTextLengthW(Child(id));
      std::wstring text(n + 1, L'\0');
      GetWindowTextW(Child(id), text.data(), n + 1);
      HDC dc = GetDC(handle);
      auto old = SelectObject(dc, small_font);
      SIZE z{};
      GetTextExtentPoint32W(dc, text.c_str(), n, &z);
      SelectObject(dc, old);
      ReleaseDC(handle, dc);
      return std::max(72, MulDiv(z.cx, 96, dpi) + 26);
    };
    int save = measured(kSave), close = measured(kClose), y = height - 47;
    if (page == Page::kDiagnostics) {
      move(kSave, width - 20 - save, y, save, 34);
      move(kClose, width - 30 - save - close, y, close, 34);
    } else {
      move(kClose, width - 20 - close, y, close, 34);
      move(kSave, width - 30 - close - save, y, save, 34);
    }
    move(kCopy, 20, y, 114, 34);
    move(kStatus, 20, height - 52, width - save - close - 70, 42);
    ShowWindow(Child(kStatus), page == Page::kConnection ? SW_HIDE : SW_SHOW);
    InvalidateRect(handle, nullptr, FALSE);
  }
  void ToggleDetails() {
    expanded = !expanded;
    RECT r;
    GetWindowRect(handle, &r);
    RECT size{0, 0, 0,
              Px(page == Page::kConnection ? (expanded ? 780 : 560)
                                           : (expanded ? 700 : 470))};
    AdjustWindowRectExForDpi(&size, GetWindowLongW(handle, GWL_STYLE), FALSE,
                             GetWindowLongW(handle, GWL_EXSTYLE), dpi);
    SetWindowPos(handle, nullptr, 0, 0, r.right - r.left,
                 size.bottom - size.top, SWP_NOMOVE | SWP_NOZORDER);
    Refresh();
  }
  void Status(Id id) {
    status_message = id;
    SetWindowTextW(Child(kStatus), Wide(id));
  }
  // The one-second timer updates data only. Rewriting the window title,
  // moving every control and invalidating the parent makes the whole panel
  // flash even when just the elapsed time has changed.
  void RefreshConnection() {
    const auto current = diagnostics::Read();
    auto view = PresentConnection(current);
    auto update = [&](int id, const std::string& text,
                      const std::string& previous) {
      if (text != previous) {
        SetWindowTextW(Child(id), base::UTF8ToWide(text).c_str());
      }
    };
    update(kHeadline, view.state, last_connection.state);
    update(kSubhead, view.note, last_connection.note);
    update(kDuration, view.duration, last_connection.duration);
    for (int i = 0; i < 9; ++i) {
      const int id = kFacts + i * 3;
      const auto& row = i < 4 ? view.network.at(i) : view.video.at(i - 4);
      const auto& old = i < 4 ? last_connection.network.at(i)
                              : last_connection.video.at(i - 4);
      update(id, row.label, old.label);
      update(id + 1, row.value, old.value);
      if (i >= 4) {
        update(id + 2, row.detail, old.detail);
      }
    }
    last_connection = std::move(view);
    if (expanded) {
      SetContent(ConnectionText(current));
    }
  }
  void Refresh() {
    if (page != Page::kConnection && page != Page::kAbout) {
      Status(status_message);
    }
    SetWindowTextW(handle.load(), base::UTF8ToWide(PageTitle(page)).c_str());
    for (auto [id, label] :
         {std::pair{kCopy,
                    page == Page::kAbout ? Id::kCopyVersion : Id::kCopySummary},
          {kSave, page == Page::kLicenses     ? Id::kExportNotices
                  : page == Page::kConnection ? Id::kExportDiagnostics
                                              : Id::kSaveDiagnostics},
          {kClose, Id::kCloseWindow},
          {kLicense, Id::kOpenSource},
          {kProject, Id::kProjectHome},
          {kRelease, Id::kReleases},
          {kFind, Id::kFindNext},
          {kSession, Id::kIncludeSession},
          {kEvents, Id::kIncludeEvents}}) {
      SetWindowTextW(Child(id), Wide(label));
    }
    if (page == Page::kLicenses) {
      for (auto [id, text] : {std::pair{kCombo, Id::kOwnLicense},
                              {kNav2, Id::kThirdPartyLicense},
                              {kNav3, Id::kRustNav},
                              {kBack, Id::kBackAbout}}) {
        SetWindowTextW(Child(id), Wide(text));
      }
      SetWindowTextW(Child(kHeadline),
                     base::UTF8ToWide(LicenseHeading(selected)).c_str());
      SetWindowTextW(Child(kSubhead), Wide(Id::kEmbeddedNotices));
      SendMessageW(Child(kSearch), EM_SETCUEBANNER, TRUE,
                   reinterpret_cast<LPARAM>(Wide(Id::kFindInNotices)));
    }
    if (page == Page::kAbout) {
      SetWindowTextW(Child(kText), base::UTF8ToWide(AboutVersion()).c_str());
      SetWindowTextW(Child(kPlatform),
                     base::UTF8ToWide(AboutPlatform()).c_str());
      SetWindowTextW(Child(kTagline), Wide(Id::kAboutTagline));
      SetWindowTextW(Child(kLicenseText), Wide(Id::kLicenseSummary));
      Layout();
      return;
    }
    if (page == Page::kConnection) {
      SetWindowTextW(Child(kGroup), Wide(Id::kVideoAcceleration));
    } else if (page == Page::kDiagnostics) {
      for (auto [id, text] : {std::pair{kHeadline, Id::kDiagnosticScope},
                              {kSubhead, Id::kDiagnosticLocalOnly},
                              {kBasic, Id::kDiagnosticBasic},
                              {kDesc, Id::kDiagnosticBasicHint},
                              {kDesc + 1, Id::kDiagnosticSessionHint},
                              {kDesc + 2, Id::kDiagnosticEventsHint},
                              {kPrivacy, Id::kDiagnosticPrivacyCard},
                              {kClose, Id::kCancel}}) {
        SetWindowTextW(Child(id), Wide(text));
      }
    }
    auto disclosure = std::wstring(expanded ? L"⌄  " : L"›  ") +
                      Wide(page == Page::kConnection ? Id::kMoreInformation
                                                     : Id::kPreviewExport);
    SetWindowTextW(Child(kMore), disclosure.c_str());
    Layout();
    if (page == Page::kConnection) {
      RefreshConnection();
      return;
    }
    std::string next;
    if (page == Page::kLicenses) {
      next = NoticeText(selected);
    }
    if (page == Page::kDiagnostics) {
      bundle = diagnostics::MakeBundle(
          snapshot,
          SendMessageW(Child(kSession), BM_GETCHECK, 0, 0) == BST_CHECKED,
          SendMessageW(Child(kEvents), BM_GETCHECK, 0, 0) == BST_CHECKED);
      next = bundle.Preview();
      std::string names;
      for (const auto& item : bundle.files) {
        if (!names.empty()) {
          names += "   ";
        }
        names += item.first;
      }
      names += "\r\n" + std::string(l10n::Tr(Id::kPreviewMatches));
      SetWindowTextW(Child(kHint), base::UTF8ToWide(names).c_str());
    }
    SetContent(std::move(next));
    if (job && job->ready()) {
      Status(job->result() ? Id::kArchiveSaved : Id::kArchiveFailed);
      job.reset();
      EnableWindow(Child(kSave), TRUE);
      EnableWindow(Child(kSession), snapshot.has_session);
      EnableWindow(Child(kEvents), TRUE);
    }
  }
  void SetContent(std::string next) {
    if (next == content) {
      return;
    }
    content = std::move(next);
    std::string crlf;
    for (char c : content) {
      if (c == '\n') {
        crlf += '\r';
      }
      crlf += c;
    }
    HWND edit = Child(kText);
    const auto first = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    // WM_SETTEXT resets the viewport and selection. Do not display the
    // intermediate scroll to the top or enable redraw on a hidden EDIT.
    const bool live = page == Page::kConnection && IsWindowVisible(edit);
    DWORD start = 0, end = 0;
    if (live) {
      SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start),
                   reinterpret_cast<LPARAM>(&end));
      SendMessageW(edit, WM_SETREDRAW, FALSE, 0);
    }
    SetWindowTextW(edit, base::UTF8ToWide(crlf).c_str());
    if (live) {
      SendMessageW(edit, EM_SETSEL, start, end);
    }
    const auto current = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    SendMessageW(edit, EM_LINESCROLL, 0, first - current);
    if (live) {
      SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
      RedrawWindow(edit, nullptr, nullptr,
                   RDW_INVALIDATE | RDW_FRAME | RDW_ERASE);
    }
  }
  void Save() {
    if (job || picker) {
      return;
    }
    l10n::ReloadLanguageForPrompt();
    if (page == Page::kLicenses) {
      bundle = LicenseBundle();
    }
    auto frozen = bundle;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
      return;
    }
    picker->SetTitle(Wide(page == Page::kLicenses ? Id::kExportNotices
                                                  : Id::kSaveDiagnostics));
    picker->SetFileName(page == Page::kLicenses ? L"wRD-licenses.zip"
                                                : L"wRD-diagnostics.zip");
    picker->SetDefaultExtension(L"zip");
    COMDLG_FILTERSPEC filter{L"ZIP", L"*.zip"};
    picker->SetFileTypes(1, &filter);
    if (SUCCEEDED(picker->Show(handle.load()))) {
      Microsoft::WRL::ComPtr<IShellItem> item;
      PWSTR path = nullptr;
      if (SUCCEEDED(picker->GetResult(&item)) &&
          SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        job = std::make_unique<ExportJob>(std::move(frozen),
                                          base::FilePath(path));
        CoTaskMemFree(path);
        EnableWindow(Child(kSave), FALSE);
        EnableWindow(Child(kSession), FALSE);
        EnableWindow(Child(kEvents), FALSE);
        Status(Id::kSavingArchive);
      }
    }
    picker.Reset();
  }
  void Find() {
    int n = GetWindowTextLengthW(Child(kSearch));
    if (!n) {
      return;
    }
    std::wstring term(n + 1, L'\0');
    GetWindowTextW(Child(kSearch), term.data(), n + 1);
    term.resize(n);
    n = GetWindowTextLengthW(Child(kText));
    std::wstring text(n + 1, L'\0');
    GetWindowTextW(Child(kText), text.data(), n + 1);
    text.resize(n);
    DWORD end = 0;
    SendMessageW(Child(kText), EM_GETSEL, 0, reinterpret_cast<LPARAM>(&end));
    auto found = text.find(term, end);
    if (found == std::wstring::npos) {
      found = text.find(term);
    }
    if (found != std::wstring::npos) {
      SendMessageW(Child(kText), EM_SETSEL, found, found + term.size());
      SendMessageW(Child(kText), EM_SCROLLCARET, 0, 0);
    }
    Status(found == std::wstring::npos ? Id::kNoSearchMatch : Id::kSearchMatch);
  }
  static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self =
        reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      self = static_cast<Window*>(
          reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
      self->handle = hwnd;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) {
      return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == WM_DRAWITEM) {
      self->DrawAboutItem(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
      return TRUE;
    }
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT ||
        msg == WM_CTLCOLORBTN) {
      HDC dc = reinterpret_cast<HDC>(wp);
      int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
      bool muted = id == kTagline || id == kPlatform || id == kLicenseText ||
                   id == kSubhead || id == kDuration || id == kGroup ||
                   id == kHint || id == kStatus ||
                   (id >= kDesc && id < kDesc + 3) ||
                   (id >= kFacts && (id - kFacts) % 3 != 1) || id == kPrivacy;
      int background = id == kPrivacy ? 6 : 0;
      SetBkColor(dc, self->AboutColor(background));
      SetTextColor(
          dc, self->AboutColor(muted ? 2
                               : (id == kText && self->page == Page::kAbout) ||
                                       id == kHeadline
                                   ? 4
                                   : 1));
      SetDCBrushColor(dc, self->AboutColor(background));
      return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    if (msg == WM_PAINT) {
      PAINTSTRUCT paint;
      HDC dc = BeginPaint(hwnd, &paint);
      RECT r;
      GetClientRect(hwnd, &r);
      self->AboutFill(dc, r, 0);
      if (self->page == Page::kLicenses) {
        RECT nav{0, 0, self->Px(166), r.bottom - self->Px(60)};
        self->AboutFill(dc, nav, 6);
      }
      if (self->page == Page::kDiagnostics) {
        RECT privacy{self->Px(24), self->Px(278), r.right - self->Px(24),
                     self->Px(352)};
        self->AboutFill(dc, privacy, 6);
      }
      if (self->page == Page::kConnection) {
        for (int y : {200, 454}) {
          RECT line{self->Px(24), self->Px(y), r.right - self->Px(24),
                    self->Px(y) + 1};
          self->AboutFill(dc, line, 3);
        }
      }
      r.top = r.bottom - self->Px(60);
      r.bottom = r.top + 1;
      self->AboutFill(dc, r, 3);
      EndPaint(hwnd, &paint);
      return 0;
    }
    if (msg == WM_SIZE) {
      self->Layout();
      return 0;
    }
    if (msg == WM_GETMINMAXINFO) {
      auto* info = reinterpret_cast<MINMAXINFO*>(lp);
      RECT minimum{0, 0,
                   self->Px(self->page == Page::kLicenses ? 680
                            : self->page == Page::kAbout  ? 480
                                                          : 560),
                   self->Px(self->page == Page::kConnection
                                ? (self->expanded ? 780 : 560)
                            : self->page == Page::kDiagnostics
                                ? (self->expanded ? 700 : 470)
                            : self->page == Page::kAbout ? 418
                                                         : 570)};
      AdjustWindowRectExForDpi(&minimum, GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                               GetWindowLongW(hwnd, GWL_EXSTYLE), self->dpi);
      info->ptMinTrackSize = {minimum.right - minimum.left,
                              minimum.bottom - minimum.top};
      return 0;
    }
    if (msg == WM_DPICHANGED) {
      self->dpi = HIWORD(wp);
      self->Fonts();
      auto* r = reinterpret_cast<RECT*>(lp);
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left,
                   r->bottom - r->top, SWP_NOZORDER);
      self->Layout();
      return 0;
    }
    if (msg == WM_TIMER) {
      l10n::RefreshLanguage();
      if (self->language != l10n::EffectiveLanguage() ||
          (self->job && self->job->ready())) {
        self->language = l10n::EffectiveLanguage();
        self->Refresh();
      } else if (self->page == Page::kConnection) {
        self->RefreshConnection();
      }
      if (self->stop) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
      }
      return 0;
    }
    if (msg == WM_COMMAND) {
      switch (LOWORD(wp)) {
        case kCopy:
          if (self->page == Page::kConnection && !self->expanded) {
            Clipboard(hwnd,
                      base::UTF8ToWide(ConnectionText(diagnostics::Read())));
          } else if (self->page == Page::kAbout) {
            Clipboard(hwnd, base::UTF8ToWide(diagnostics::VersionInfo(
                                diagnostics::Read().host)));
          } else {
            Clipboard(hwnd, base::UTF8ToWide(self->content));
          }
          break;
        case kLicense:
          Show(self->owner, Page::kLicenses);
          break;
        case kProject:
          Url(hwnd, ProjectUrl());
          break;
        case kRelease:
          Url(hwnd, ReleasesUrl());
          break;
        case kSave:
          if (self->page == Page::kConnection) {
            Show(self->owner, Page::kDiagnostics);
          } else {
            self->Save();
          }
          break;
        case kClose:
        case IDCANCEL:
          PostMessageW(hwnd, WM_CLOSE, 0, 0);
          break;
        case kFind:
          self->Find();
          break;
        case kCombo:
        case kNav2:
        case kNav3:
          self->selected = LOWORD(wp) == kCombo  ? 0
                           : LOWORD(wp) == kNav2 ? 1
                                                 : 2;
          self->Refresh();
          break;
        case kMore:
          self->ToggleDetails();
          break;
        case kBack:
          Show(self->owner, Page::kAbout);
          break;
        case kSession:
        case kEvents:
          self->Refresh();
          break;
      }
      return 0;
    }
    if (msg == WM_CLOSE) {
      if (self->picker) {
        self->picker->Close(E_ABORT);
      }
      DestroyWindow(hwnd);
      return 0;
    }
    if (msg == WM_DESTROY) {
      KillTimer(hwnd, 1);
      PostQuitMessage(0);
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }
  void Run() {
    base::win::ScopedCOMInitializer com;
    WNDCLASSEXW cls{sizeof(cls)};
    cls.lpfnWndProc = Proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.lpszClassName = kClass;
    cls.hIcon = icon;
    RegisterClassExW(&cls);
    dpi = GetDpiForWindow(owner);
    if (!dpi) {
      dpi = 96;
    }
    DWORD style = page == Page::kAbout ? WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU
                                       : WS_OVERLAPPEDWINDOW;
    RECT bounds{0, 0,
                Px(page == Page::kAbout      ? 480
                   : page == Page::kLicenses ? 680
                                             : 560),
                Px(page == Page::kAbout         ? 418
                   : page == Page::kConnection  ? 560
                   : page == Page::kDiagnostics ? 470
                                                : 570)};
    AdjustWindowRectExForDpi(&bounds, style, FALSE, WS_EX_CONTROLPARENT, dpi);
    HWND hwnd = CreateWindowExW(
        WS_EX_CONTROLPARENT | WS_EX_COMPOSITED, kClass, L"wRemoteDesktop",
        style, CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left,
        bounds.bottom - bounds.top, nullptr, nullptr, cls.hInstance, this);
    if (!hwnd) {
      finished = true;
      return;
    }
    dpi = GetDpiForWindow(hwnd);
    Fonts();
    if (page == Page::kAbout) {
      for (int id :
           {kText, kName, kTagline, kPlatform, kCopyright, kLicenseText}) {
        Add(id, L"STATIC", SS_LEFT);
      }
      Add(kIcon, L"STATIC", SS_OWNERDRAW);
      SetWindowTextW(Child(kName), L"wRemoteDesktop");
      SetWindowTextW(Child(kCopyright), L"© 2026 wingerZYM");
      for (int id : {kCopy, kLicense, kProject, kRelease, kClose}) {
        Add(id, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
      }
      Fonts();
    } else {
      Add(kText, L"EDIT",
          ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL |
              WS_TABSTOP);
      SendMessageW(Child(kText), EM_SETLIMITTEXT, 16 * 1024 * 1024, 0);
      Add(kStatus, L"STATIC", 0);
      Add(kClose, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
      if (page == Page::kConnection) {
        Add(kCopy, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
      }
      Add(kSave, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
    }
    if (page != Page::kAbout) {
      Add(kHeadline, L"STATIC", SS_LEFT);
      Add(kSubhead, L"STATIC", SS_LEFT);
    }
    if (page == Page::kLicenses) {
      for (int id : {kCombo, kNav2, kNav3, kBack, kFind}) {
        Add(id, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
      }
      Add(kSearch, L"EDIT", ES_AUTOHSCROLL | WS_TABSTOP);
      Status(Id::kOfflineAvailable);
    } else if (page == Page::kConnection) {
      Add(kDuration, L"STATIC", SS_RIGHT);
      Add(kGroup, L"STATIC", SS_LEFT);
      Add(kMore, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
      for (int id = kFacts; id < kFacts + 27; ++id) {
        if (id < kFacts + 12 && (id - kFacts) % 3 == 2) {
          continue;
        }
        Add(id, L"STATIC", SS_LEFT);
      }
    } else if (page == Page::kDiagnostics) {
      for (int id : {kBasic, kSession, kEvents}) {
        Add(id, L"BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP);
        SendMessageW(Child(id), BM_SETCHECK, BST_CHECKED, 0);
      }
      EnableWindow(Child(kBasic), FALSE);
      EnableWindow(Child(kSession), snapshot.has_session);
      for (int id : {kDesc, kDesc + 1, kDesc + 2, kPrivacy, kHint}) {
        Add(id, L"STATIC", SS_LEFT);
      }
      Add(kMore, L"BUTTON", BS_OWNERDRAW | WS_TABSTOP);
      Status(Id::kDiagnosticLimit);
    }
    Fonts();
    Refresh();
    Layout();
    SetTimer(hwnd, 1, 1000, nullptr);
    if (stop) {
      PostMessageW(hwnd, WM_CLOSE, 0, 0);
    } else {
      ShowWindow(hwnd, SW_SHOWNORMAL);
    }
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (!IsDialogMessageW(hwnd, &message)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
    }
    handle = nullptr;
    if (font) {
      DeleteObject(font);
    }
    for (auto f : {heading_font, small_font, version_font}) {
      if (f) {
        DeleteObject(f);
      }
    }
    finished = true;
  }
};
void Show(HWND owner, Page page) {
  auto& r = Windows();
  std::lock_guard lock(r.lock);
  std::erase_if(r.windows,
                [](const auto& window) { return window->finished.load(); });
  if (r.closing.contains(owner)) {
    return;
  }
  for (auto& w : r.windows) {
    if (w->owner == owner && w->page == page && !w->finished) {
      if (HWND hwnd = w->handle) {
        ShowWindowAsync(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
      }
      return;
    }
  }
  auto window = std::make_unique<Window>(owner, page);
  auto* ptr = window.get();
  ptr->thread = std::thread([ptr] { ptr->Run(); });
  r.windows.push_back(std::move(window));
}
constexpr std::pair<Command, Id> kCommands[] = {
    {Command::kPreferences, Id::kPreferences},
    {Command::kConnection, Id::kConnectionInfo},
    {Command::kDiagnostics, Id::kExportDiagnostics},
    {Command::kHelp, Id::kHelpDocs},
    {Command::kFeedback, Id::kFeedback},
    {Command::kAbout, Id::kAboutApp},
    {Command::kExit, Id::kQuit}};
}  // namespace
void AppendWinMenu(HMENU menu) {
  if (GetMenuState(menu, static_cast<UINT>(Command::kAbout), MF_BYCOMMAND) !=
      UINT(-1)) {
    return;
  }
  for (auto [command, id] : kCommands) {
    if (command == Command::kPreferences && GetMenuState(menu, static_cast<UINT>(command), MF_BYCOMMAND) != UINT(-1))
      continue;
    if (command == Command::kConnection || command == Command::kHelp ||
        command == Command::kAbout || command == Command::kExit) {
      AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(command), Wide(id));
  }
}
void RefreshWinMenu(HMENU menu) {
  for (auto [command, id] : kCommands) {
    ModifyMenuW(menu, static_cast<UINT>(command), MF_BYCOMMAND | MF_STRING,
                static_cast<UINT_PTR>(command), Wide(id));
  }
}
bool HandleWinCommand(HWND owner, unsigned id) {
  if (id == static_cast<unsigned>(Command::kPreferences)) {
    ShowWinSettings(owner);
    return true;
  }
  if (id < static_cast<unsigned>(Command::kConnection) ||
      id > static_cast<unsigned>(Command::kExit)) {
    return false;
  }
  auto command = static_cast<Command>(id);
  if (command == Command::kExit) {
    PostMessageW(owner, WM_CLOSE, 0, 0);
  } else if (command == Command::kHelp || command == Command::kFeedback) {
    Url(owner, command == Command::kHelp ? HelpUrl() : FeedbackUrl());
  } else {
    Show(owner, command == Command::kAbout        ? Page::kAbout
                : command == Command::kConnection ? Page::kConnection
                                                  : Page::kDiagnostics);
  }
  return true;
}
void CloseWinWindows(HWND owner) {
  auto& r = Windows();
  std::vector<std::unique_ptr<Window>> finished;
  {
    std::lock_guard lock(r.lock);
    r.closing.insert(owner);
    for (auto it = r.windows.begin(); it != r.windows.end();) {
      if ((*it)->owner != owner) {
        ++it;
        continue;
      }
      (*it)->stop = true;
      if (HWND hwnd = (*it)->handle) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
      }
      finished.push_back(std::move(*it));
      it = r.windows.erase(it);
    }
  }
  finished.clear();
  std::lock_guard lock(r.lock);
  r.closing.erase(owner);
}
}  // namespace remote_desktop::support
