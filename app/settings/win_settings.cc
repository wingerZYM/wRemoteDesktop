#include <windows.h>

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <array>

#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "remote_desktop/app/settings/presentation.h"
#include "remote_desktop/app/support/ui.h"

namespace remote_desktop::support {
namespace {
using l10n::Id;
using l10n::Wide;

// Modeless on the UI thread so video, disconnect and Stop sharing remain live.
HWND active = nullptr;
constexpr int kFirstPage = 3010, kFirstField = 3050, kTitle = 3060,
              kNote = 3070;
constexpr int kHint = 3100, kHeading = 3101, kIntro = 3102;
constexpr int kWidth = 712, kHeight = 500, kSidebar = 154;
constexpr COLORREF kBlue = RGB(30, 96, 203), kInk = RGB(19, 39, 68),
                   kMuted = RGB(73, 96, 127), kLine = RGB(221, 230, 242),
                   kNav = RGB(244, 247, 251), kWhite = RGB(255, 255, 255);

void PaintBox(HDC dc, RECT r, COLORREF fill, COLORREF stroke, int radius) {
  auto old_brush = SelectObject(dc, GetStockObject(DC_BRUSH));
  auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
  SetDCBrushColor(dc, fill);
  SetDCPenColor(dc, stroke);
  RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
  SelectObject(dc, old_pen);
  SelectObject(dc, old_brush);
}

struct NativeSettings {
  NativeSettings() = default;
  ~NativeSettings() {
    for (auto font : fonts) {
      DeleteObject(font);
    }
  }
  prefs::Editor editor;
  std::vector<prefs::Row> rows;
  HWND window = nullptr;
  enum Font { kBody, kSmall, kStrong, kLarge, kBrand };
  std::array<HFONT, 5> fonts{};
  UINT dpi = USER_DEFAULT_SCREEN_DPI;
  bool save_failed = false;
  int Scale(int v) const { return MulDiv(v, dpi, USER_DEFAULT_SCREEN_DPI); }
  RECT Box(int x, int y, int w, int h) const {
    return {Scale(x), Scale(y), Scale(x + w), Scale(y + h)};
  }
  HWND Item(int id) const { return GetDlgItem(window, id); }
  bool Live() const { return editor.page == prefs::kLivePage; }
  HWND Control(const wchar_t* type, const wchar_t* text, int id, DWORD style) {
    auto control = CreateWindowExW(
        0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
    if (style & WS_TABSTOP || (id >= kFirstPage && id < kFirstPage + 4)) {
      SetWindowSubclass(control, ControlProc, 1,
                        reinterpret_cast<DWORD_PTR>(this));
    }
    return control;
  }
  void Layout() {
    auto place = [&](int id, int x, int y, int width, int height, Font font) {
      HWND child = Item(id);
      SetWindowFont(child, fonts[font], FALSE);
      RECT r = Box(x, y, width, height);
      SetWindowPos(child, nullptr, r.left, r.top, r.right - r.left,
                   r.bottom - r.top, SWP_NOACTIVATE | SWP_NOZORDER);
    };
    for (int i = 0; i < 4; i++) {
      place(kFirstPage + i, 10, 70 + 49 * i, 134, 44, kBody);
    }
    place(kHeading, 178, 72, 510, 28, kLarge);
    place(kIntro, 178, 102, 510, 22, kSmall);
    for (size_t i = 0; i < rows.size(); ++i) {
      int y = 132 + 74 * i;
      const auto& row = rows.at(i);
      const bool toggle = IsToggle(row);
      const bool readonly =
          row.field == prefs::kCount && !row.enabled && !row.choices.empty();
      const bool combo = !readonly && !toggle && !row.choices.empty();
      int width = toggle ? 42 : readonly || Live() ? 190 : 156;
      const int text_width = 510 - width - 14;
      place(kTitle + i, 178, y + (Detail(row) == Id::kEmpty ? 25 : 12),
            text_width, 23, kStrong);
      if (Item(kNote + i)) {
        place(kNote + i, 178, y + 37, text_width, 35, kSmall);
      }
      place(kFirstField + i, 688 - width, y + 19, width, combo ? 232 : 36,
            kBody);
      if (combo) {
        auto h = Item(kFirstField + i);
        SendMessageW(h, CB_SETITEMHEIGHT, 0, Scale(26));
        SendMessageW(h, CB_SETITEMHEIGHT, -1, Scale(35) - 6);
        RECT field{};
        GetClientRect(h, &field);
        int actual = static_cast<int>(SendMessageW(h, CB_GETITEMHEIGHT, -1, 0));
        if (actual > 0 && field.bottom != Scale(35)) {
          SendMessageW(h, CB_SETITEMHEIGHT, -1,
                       actual + Scale(35) - field.bottom);
        }
        SendMessageW(h, CB_SETDROPPEDWIDTH, Scale(205), 0);
      }
    }
    place(kHint, 18, 443, 496, 50, kSmall);
    place(IDCANCEL, 534, 450, 75, 36, kBody);
    place(IDOK, 618, 450, 75, 36, kStrong);
    RedrawWindow(window, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
  }

  void Stroke(HDC dc,
              int x,
              int y,
              std::initializer_list<POINT> points,
              COLORREF ink,
              int weight = 1) const {
    HPEN pen = CreatePen(PS_SOLID, std::max(1, Scale(weight)), ink);
    auto old = SelectObject(dc, pen);
    bool first = true;
    for (auto p : points) {
      if (first) {
        MoveToEx(dc, Scale(x + p.x), Scale(y + p.y), nullptr);
      } else {
        LineTo(dc, Scale(x + p.x), Scale(y + p.y));
      }
      first = false;
    }
    SelectObject(dc, old);
    DeleteObject(pen);
  }
  void Text(HDC dc,
            RECT area,
            const wchar_t* text,
            Font font,
            COLORREF ink,
            UINT align = DT_LEFT) const {
    auto old = SelectObject(dc, fonts[font]);
    SetTextColor(dc, ink);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(
        dc, text, -1, &area,
        DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
    SelectObject(dc, old);
  }
  void Icon(HDC dc, int page, COLORREF ink, COLORREF bg) const {
    auto line = [&](std::initializer_list<POINT> path) {
      Stroke(dc, 10, 12, path, ink);
    };
    switch (page) {
      case 0:
        for (int i = 0; i < 3; ++i) {
          int y = 5 + i * 5, x = i == 1 ? 12 : 6;
          line({{2, y}, {17, y}});
          PaintBox(dc, Box(x + 8, y + 10, 5, 5), bg, ink, Scale(5));
        }
        break;
      case 1:
        PaintBox(dc, Box(12, 16, 16, 12), bg, ink, Scale(4));
        line({{4, 12}, {7, 8}, {10, 11}, {12, 9}, {15, 12}});
        line({{10, 15}, {10, 18}});
        line({{6, 17}, {15, 17}});
        break;
      case 2:
        line({{10, 2},
              {17, 5},
              {17, 9},
              {15, 14},
              {10, 18},
              {5, 14},
              {3, 9},
              {3, 5},
              {10, 2}});
        line({{6, 9}, {9, 12}, {14, 7}});
        break;
      case 3:
        line({{3, 7}, {17, 7}, {13, 3}});
        line({{17, 13}, {3, 13}, {7, 17}});
        break;
    }
  }
  void Background(HDC dc) const {
    auto block = [&](RECT r, COLORREF color) {
      SetDCBrushColor(dc, color);
      FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };
    block(Box(0, 0, kWidth, kHeight), kWhite);
    block(Box(0, 54, kSidebar, 382), kNav);
    block(Box(kSidebar - 1, 54, 1, 382), kLine);
    for (int y : {53, 436}) {
      block(Box(0, y, kWidth, 1), kLine);
    }
    PaintBox(dc, Box(22, 18, 23, 16), kWhite, kBlue, Scale(5));
    Stroke(dc, 22, 18, {{5, 6}, {16, 6}, {13, 3}}, kBlue);
    Stroke(dc, 22, 18, {{17, 10}, {6, 10}, {9, 13}}, kBlue);
    block(Box(33, 34, 1, 4), kBlue);
    block(Box(29, 37, 9, 1), kBlue);
    Text(dc, Box(57, 0, 122, 53), L"wRemoteDesktop", kBrand, kInk);
    block(Box(182, 20, 1, 15), kLine);
    Text(dc, Box(195, 0, 245, 53), Wide(Id::kSettings), kStrong, kInk);
    for (size_t i = 1; i < rows.size(); i++) {
      block(Box(178, 132 + i * 74, 510, 1), kLine);
    }
  }
  void Draw(HWND h, HDC dc) const {
    const int id = GetDlgCtrlID(h);
    const bool enabled = IsWindowEnabled(h);
    const bool focused =
        GetFocus() == h &&
        !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const bool nav = id >= kFirstPage && id < kFirstPage + 4;
    RECT r{};
    GetClientRect(h, &r);
    FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
    wchar_t caption[256]{};
    GetWindowTextW(h, caption, std::size(caption));
    if (nav) {
      bool selected = editor.page == id - kFirstPage;
      auto bg = selected ? RGB(224, 237, 254) : kNav;
      auto ink = selected ? kBlue : kInk;
      SetDCBrushColor(dc, kNav);
      FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
      if (selected) {
        PaintBox(dc, r, bg, bg, Scale(14));
        PaintBox(dc, Box(0, 13, 3, 18), kBlue, kBlue, Scale(3));
      }
      Icon(dc, id - kFirstPage, ink, bg);
      r.left += Scale(37);
      Text(dc, r, Wide(prefs::kPages.at(id - kFirstPage)),
           selected ? kStrong : kBody, ink);
    } else if (id >= kFirstField && IsToggle(rows.at(id - kFirstField))) {
      const bool checked = IsDlgButtonChecked(window, id) == BST_CHECKED;
      COLORREF color =
          enabled ? (checked ? kBlue : RGB(132, 151, 174)) : RGB(210, 219, 231);
      PaintBox(dc, Box(2, 7, 38, 22), color, color, Scale(22));
      PaintBox(dc, Box(checked ? 21 : 5, 10, 16, 16), kWhite, kWhite,
               Scale(16));
    } else {
      bool combo =
          id >= kFirstField && !rows.at(id - kFirstField).choices.empty();
      const bool primary = id == IDOK;
      const bool pressed = !combo && (Button_GetState(h) & BST_PUSHED);
      COLORREF bg = primary   ? (enabled ? pressed ? RGB(20, 70, 152) : kBlue
                                         : RGB(135, 169, 220))
                    : pressed ? RGB(231, 240, 252)
                              : kWhite;
      PaintBox(dc, r, bg, focused ? kBlue : primary ? bg : kLine, Scale(11));
      auto ink = primary ? kWhite : enabled ? kInk : kMuted;
      if (combo) {
        int right = r.right - Scale(12), mid = r.bottom / 2;
        auto pen = CreatePen(PS_SOLID, Scale(2), ink);
        auto old = SelectObject(dc, pen);
        MoveToEx(dc, right - Scale(4), mid - Scale(2), nullptr);
        LineTo(dc, right, mid + Scale(2));
        LineTo(dc, right + Scale(4), mid - Scale(2));
        SelectObject(dc, old);
        DeleteObject(pen);
        r.left += Scale(12);
        r.right -= Scale(21);
      }
      Text(dc, r, caption, primary ? kStrong : kBody, ink,
           combo ? DT_LEFT : DT_CENTER);
    }
    if (focused) {
      GetClientRect(h, &r);
      InflateRect(&r, -Scale(3), -Scale(3));
      DrawFocusRect(dc, &r);
    }
  }
  // Keep the real Windows controls for keyboard navigation, checked states,
  // accessibility and the drop-down list. Only the appearance is custom.
  static LRESULT CALLBACK ControlProc(HWND h,
                                      UINT msg,
                                      WPARAM wp,
                                      LPARAM lp,
                                      UINT_PTR,
                                      DWORD_PTR data) {
    auto* state = reinterpret_cast<NativeSettings*>(data);
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
      PAINTSTRUCT ps{};
      auto dc =
          msg == WM_PAINT ? BeginPaint(h, &ps) : reinterpret_cast<HDC>(wp);
      int saved = SaveDC(dc);
      state->Draw(h, dc);
      RestoreDC(dc, saved);
      if (msg == WM_PAINT) {
        EndPaint(h, &ps);
      }
      return 0;
    }
    auto result = DefSubclassProc(h, msg, wp, lp);
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE ||
        msg == WM_UPDATEUISTATE || msg == BM_SETCHECK || msg == BM_SETSTATE ||
        msg == CB_SETCURSEL || msg == WM_MOUSELEAVE) {
      InvalidateRect(h, nullptr, FALSE);
    }
    return result;
  }
  void ChangeDpi(UINT next, const RECT* suggested) {
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(suggested
                        ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST)
                        : MonitorFromWindow(GetWindow(window, GW_OWNER),
                                            MONITOR_DEFAULTTONEAREST),
                    &info);
    const auto& work = info.rcWork;
    // Keep the footer reachable on a smaller monitor. Non-client metrics
    // still follow the monitor DPI even when we have to shrink the content.
    RECT frame{};
    AdjustWindowRectExForDpi(&frame, GetWindowLongW(window, GWL_STYLE), FALSE,
                             GetWindowLongW(window, GWL_EXSTYLE), next);
    constexpr int width = kWidth, height = kHeight;
    const int border = frame.right - frame.left;
    const int caption = frame.bottom - frame.top;
    // Round down here so the scaled client never exceeds the work area.
    const int max_x = (work.right - work.left - border) * 96 / width;
    const int max_y = (work.bottom - work.top - caption) * 96 / height;
    dpi = std::max(1, std::min({static_cast<int>(next), max_x, max_y}));
    auto old = fonts;
    auto make = [&](int pixels, int weight) {
      return CreateFontW(-Scale(pixels), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                         l10n::EffectiveLanguage() == l10n::Language::kChinese
                             ? L"Microsoft YaHei UI"
                             : L"Segoe UI");
    };
    fonts = {make(13, FW_NORMAL), make(12, FW_NORMAL), make(14, FW_SEMIBOLD),
             make(19, FW_BOLD), make(13, FW_MEDIUM)};
    int w = Scale(width) + border, h = Scale(height) + caption;
    int x = suggested ? suggested->left : (work.left + work.right - w) / 2;
    int y = suggested ? suggested->top : (work.top + work.bottom - h) / 2;
    x = std::clamp<LONG>(x, work.left, std::max(work.left, work.right - w));
    y = std::clamp<LONG>(y, work.top, std::max(work.top, work.bottom - h));
    SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    Layout();
    for (auto hfont : old) {
      if (hfont) {
        DeleteObject(hfont);
      }
    }
  }
  void Status() {
    const bool dirty = editor.dirty();
    std::wstring message;
    if (!Live() && (save_failed || !editor.writable())) {
      message = base::UTF8ToWide(editor.Hint());
    } else {
      message = Wide(dirty ? Id::kPrefDraft : Id::kPrefLocal);
    }
    SetDlgItemTextW(window, kHint, message.c_str());
    EnableWindow(Item(IDOK), !Live() && editor.writable() && dirty);
  }
  void Fill() {
    for (size_t i = 0; i < rows.size(); i++) {
      for (int id : {kFirstField, kTitle, kNote}) {
        if (Item(id + i)) {
          DestroyWindow(Item(id + i));
        }
      }
    }
    rows = prefs::DisplayRows(editor);
    SetDlgItemTextW(window, kHeading, Wide(prefs::kPages.at(editor.page)));
    constexpr std::array intro{Id::kPrefAccount, Id::kPrefNext,
                               Id::kPrefPrivacyNote};
    SetDlgItemTextW(window, kIntro,
                    Live() ? base::UTF8ToWide(editor.Hint()).c_str()
                           : Wide(intro.at(editor.page)));
    for (size_t i = 0; i < rows.size(); ++i) {
      auto& r = rows.at(i);
      const int id = kFirstField + i;
      auto title = prefs::DisplayTitle(r);
      Control(L"STATIC", Wide(title), kTitle + i, SS_CENTERIMAGE | SS_NOPREFIX);
      if (Detail(r) != Id::kEmpty) {
        Control(L"STATIC", Wide(Detail(r)), kNote + i, SS_NOPREFIX);
      }
      HWND h;
      if (IsToggle(r)) {
        h = Control(L"BUTTON", Wide(title), id,
                    WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE);
        Button_SetCheck(h, r.selected ? BST_CHECKED : BST_UNCHECKED);
      } else if (r.choices.empty()) {
        h = Control(L"BUTTON",
                    Wide(r.selected ? Id::kPrefGoOn : Id::kPrefGoOff), id,
                    WS_TABSTOP | BS_PUSHBUTTON);
      } else if (r.field == prefs::kCount && !r.enabled) {
        Control(L"STATIC", base::UTF8ToWide(r.choices.at(r.selected)).c_str(),
                id, SS_CENTERIMAGE | SS_RIGHT | SS_NOPREFIX);
        continue;
      } else {
        h = Control(L"COMBOBOX", L"", id,
                    WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED |
                        CBS_HASSTRINGS | WS_VSCROLL);
        for (auto& choice : r.choices) {
          ComboBox_AddString(h, base::UTF8ToWide(choice).c_str());
        }
        ComboBox_SetCurSel(h, r.selected);
      }
      EnableWindow(h, r.enabled);
    }
    for (int id : {IDCANCEL, IDOK}) {
      SetWindowPos(Item(id), HWND_BOTTOM, 0, 0, 0, 0,
                   SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    }
    Layout();
    Status();
  }
  void Choose(int id, int selection) {
    auto& row = rows.at(id - kFirstField);
    if (!row.enabled || selection < 0 ||
        size_t(selection) >= row.choices.size()) {
      return;
    }
    editor.Choose(row, selection);
    row.selected = selection;
    if (Item(kNote + id - kFirstField)) {
      SetDlgItemTextW(window, kNote + id - kFirstField, Wide(Detail(row)));
    }
    Status();
    InvalidateRect(Item(id), nullptr, FALSE);
  }
  void Init(HWND hwnd) {
    window = hwnd;
    SetDialogDpiChangeBehavior(hwnd, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
    SetWindowTextW(hwnd, Wide(Id::kSettings));
    for (size_t i = 0; i < prefs::kPages.size(); ++i) {
      std::wstring label = Wide(prefs::kPages.at(i));
      base::ReplaceChars(label, L"&", L"&&", &label);
      Control(
          L"BUTTON", label.c_str(), kFirstPage + i,
          BS_AUTORADIOBUTTON | BS_PUSHLIKE | (i ? 0 : WS_GROUP | WS_TABSTOP));
    }
    CheckRadioButton(hwnd, kFirstPage, kFirstPage + 3, kFirstPage);
    Control(L"STATIC", L"", kHeading, WS_GROUP | SS_CENTERIMAGE | SS_NOPREFIX);
    Control(L"STATIC", L"", kIntro, SS_CENTERIMAGE | SS_NOPREFIX);
    Control(L"STATIC", L"", kHint, SS_CENTERIMAGE | SS_NOPREFIX);
    Control(L"BUTTON", Wide(Id::kCancel), IDCANCEL, WS_TABSTOP | BS_PUSHBUTTON);
    Control(L"BUTTON", Wide(Id::kPrefApply), IDOK,
            WS_TABSTOP | BS_DEFPUSHBUTTON);
    ChangeDpi(GetDpiForWindow(hwnd), nullptr);
    Fill();
    SetTimer(hwnd, 1, 600, nullptr);
    SetFocus(GetDlgItem(hwnd, kFirstPage));
  }
};
INT_PTR CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* state =
      reinterpret_cast<NativeSettings*>(GetWindowLongPtrW(hwnd, DWLP_USER));
  if (msg == WM_INITDIALOG) {
    active = hwnd;
    auto* settings = new NativeSettings;
    SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(settings));
    settings->Init(hwnd);
    return FALSE;
  }
  if (!state) {
    return FALSE;
  }
  if (msg == WM_NCDESTROY) {
    active = nullptr;
    SetWindowLongPtrW(hwnd, DWLP_USER, 0);
    delete state;
    return FALSE;
  }
  auto& editor = state->editor;
  if (msg == WM_PRINT) {
    // Finish drawing the child controls before the capturing thread reads its
    // DIB.
    DefWindowProcW(hwnd, msg, wp, lp);
    GdiFlush();
    return TRUE;
  }
  if (msg == WM_ERASEBKGND || msg == WM_PRINTCLIENT) {
    auto dc = reinterpret_cast<HDC>(wp);
    auto saved = SaveDC(dc);
    state->Background(dc);
    RestoreDC(dc, saved);
    return TRUE;
  }
  if (msg == WM_DRAWITEM) {
    auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
    if (item.CtlType != ODT_COMBOBOX || item.CtlID < kFirstField ||
        item.CtlID - kFirstField >= state->rows.size()) {
      return FALSE;
    }
    const auto& choices = state->rows.at(item.CtlID - kFirstField).choices;
    if (item.itemID >= choices.size()) {
      return FALSE;
    }
    const bool selected = item.itemState & ODS_SELECTED;
    auto area = item.rcItem;
    FillRect(item.hDC, &area,
             GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
    area.left += state->Scale(8);
    int saved = SaveDC(item.hDC);
    state->Text(item.hDC, area,
                base::UTF8ToWide(choices.at(item.itemID)).c_str(),
                NativeSettings::kBody,
                GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
    RestoreDC(item.hDC, saved);
    if (item.itemState & ODS_FOCUS) {
      DrawFocusRect(item.hDC, &item.rcItem);
    }
    return TRUE;
  }
  if (msg == WM_CTLCOLORSTATIC) {
    auto dc = reinterpret_cast<HDC>(wp);
    const int control = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
    SetTextColor(dc,
                 (control == kHeading || (control >= kTitle && control < kNote))
                     ? kInk
                     : kMuted);
    SetBkColor(dc, kWhite);
    return reinterpret_cast<INT_PTR>(GetStockObject(WHITE_BRUSH));
  }
  if (msg == WM_DPICHANGED) {
    state->ChangeDpi(HIWORD(wp), reinterpret_cast<const RECT*>(lp));
    return TRUE;
  }
  if (msg == WM_TIMER) {
    if (editor.CheckWritable() || (editor.page == prefs::kLivePage &&
                                   prefs::DisplayRows(editor) != state->rows)) {
      state->Fill();
    }
    return TRUE;
  }
  if (msg == WM_CLOSE) {
    if (!editor.dirty() ||
        MessageBoxW(hwnd, Wide(Id::kPrefDiscard), Wide(Id::kSettings),
                    MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
      DestroyWindow(hwnd);
    }
    return TRUE;
  }
  if (msg != WM_COMMAND) {
    return FALSE;
  }
  const int id = LOWORD(wp);
  if (id == IDCANCEL) {
    DestroyWindow(hwnd);
  } else if (id == IDOK) {
    if (editor.page != prefs::kLivePage && editor.SaveDraft()) {
      DestroyWindow(hwnd);
    } else {
      state->save_failed = true;
      state->Status();
    }
  } else if (id >= kFirstPage && id < kFirstPage + 4 &&
             HIWORD(wp) == BN_CLICKED) {
    editor.page = id - kFirstPage;
    state->Fill();
  } else if (id >= kFirstField &&
             size_t(id - kFirstField) < state->rows.size()) {
    auto row = state->rows.at(id - kFirstField);
    if (IsToggle(row) && HIWORD(wp) == BN_CLICKED) {
      state->Choose(id, IsDlgButtonChecked(hwnd, id) == BST_CHECKED ? 1 : 0);
    } else if (row.choices.empty() && HIWORD(wp) == BN_CLICKED) {
      if (editor.dirty() &&
          MessageBoxW(hwnd, Wide(Id::kPrefDiscard), Wide(Id::kSettings),
                      MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) {
        return TRUE;
      }
      editor.Choose(row, 0);
      DestroyWindow(hwnd);
    } else if (HIWORD(wp) == CBN_SELCHANGE) {
      state->Choose(id, ComboBox_GetCurSel(GetDlgItem(hwnd, id)));
    }
  } else {
    return FALSE;
  }
  return TRUE;
}
}  // namespace

bool DispatchWinSettingsMessage(MSG* message) {
  return active && IsDialogMessageW(active, message);
}

void ShowWinSettings(HWND owner) {
  if (active) {
    SetForegroundWindow(active);
    return;
  }
  struct alignas(DWORD) Template {
    DLGTEMPLATE dialog;
    WORD no_menu, no_class, no_title;
  } data{};
  data.dialog.style =
      WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER;
  HWND dialog = CreateDialogIndirectParamW(
      GetModuleHandleW(nullptr), &data.dialog, owner, SettingsProc, 0);
  if (dialog) {
    ShowWindow(dialog, SW_SHOWNORMAL);
  }
}
}  // namespace remote_desktop::support
