#include <windows.h>
#include "testing/gtest/include/gtest/gtest.h"

#include <windowsx.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "base/at_exit.h"
#include "base/base_paths_win.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "base/win/scoped_gdi_object.h"
#include "base/win/scoped_hdc.h"
#include "base/win/scoped_select_object.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/app/support/ui.h"
#include "base/functional/bind.h"
#include "remote_desktop/host/manual_control.h"
#include "remote_desktop/host/win/sharing_bar.h"
#include "remote_desktop/host/win/sharing_resources.h"

namespace {
using namespace remote_desktop;

constexpr int kPage = 3010, kField = 3050, kHint = 3100;

void Key(UINT key, bool shift = false) {
  // Only the current test thread's key state and dialog receive these keys.
  BYTE keys[256]{};
  EXPECT_TRUE(GetKeyboardState(keys));
  BYTE saved = keys[VK_SHIFT];
  keys[VK_SHIFT] = shift ? 0x80 : 0;
  EXPECT_TRUE(SetKeyboardState(keys));
  for (UINT msg : {WM_KEYDOWN, WM_KEYUP}) {
    MSG event{GetFocus(), msg, key, 1};
    if (!support::DispatchWinSettingsMessage(&event)) {
      DispatchMessageW(&event);
    }
  }
  keys[VK_SHIFT] = saved;
  EXPECT_TRUE(SetKeyboardState(keys));
}

void CheckLayout(HWND window, int dpi) {
  // Move the same dialog back and forth, retaining the focused control.
  HWND focus = GetFocus();
  RECT target{};
  EXPECT_TRUE(GetWindowRect(window, &target));
  target.right = target.left + MulDiv(600, dpi, 96);
  target.bottom = target.top + MulDiv(460, dpi, 96);
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi, dpi),
               reinterpret_cast<LPARAM>(&target));
  EXPECT_EQ(GetFocus(), focus);
  MONITORINFO monitor{sizeof(monitor)};
  EXPECT_TRUE(GetMonitorInfoW(
      MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST), &monitor));
  RECT outer{}, visible{};
  EXPECT_TRUE(GetWindowRect(window, &outer));
  EXPECT_TRUE(IntersectRect(&visible, &outer, &monitor.rcWork));
  EXPECT_TRUE(EqualRect(&visible, &outer));
  // The physical non-client frame does not switch DPI on a synthetic move.
  // Measure the available content size using the requested monitor's frame.
  RECT frame{};
  EXPECT_TRUE(
      AdjustWindowRectExForDpi(&frame, GetWindowLongW(window, GWL_STYLE), FALSE,
                               GetWindowLongW(window, GWL_EXSTYLE), dpi));
  const int available_w =
      monitor.rcWork.right - monitor.rcWork.left - (frame.right - frame.left);
  const int available_h =
      monitor.rcWork.bottom - monitor.rcWork.top - (frame.bottom - frame.top);
  const int effective =
      std::min({dpi, available_w * 96 / 712, available_h * 96 / 500});
  EXPECT_GT(effective, 0);
  if (dpi != effective) {
    std::fprintf(stderr, "Fit %d DPI to %d DPI within %dx%d available pixels\n",
                 dpi, effective, available_w, available_h);
  }
  RECT client{};
  EXPECT_TRUE(GetClientRect(window, &client));
  MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&client), 2);
  std::vector<RECT> rects;
  for (auto child = GetWindow(window, GW_CHILD); child;
       child = GetWindow(child, GW_HWNDNEXT)) {
    RECT bounds{};
    EXPECT_TRUE(GetWindowRect(child, &bounds));
    const int id = GetDlgCtrlID(child);
    if (id == kPage) {
      EXPECT_EQ(bounds.left - client.left, MulDiv(10, effective, 96));
    }
    RECT overlap{};
    EXPECT_TRUE(IntersectRect(&overlap, &client, &bounds) &&
                EqualRect(&overlap, &bounds));
    for (const auto& other : rects) {
      EXPECT_TRUE(!IntersectRect(&overlap, &other, &bounds));
    }
    rects.push_back(bounds);
    HDC dc = GetDC(child);
    auto font = GetWindowFont(child);
    EXPECT_TRUE(font);
    auto old = SelectObject(dc, font);
    TEXTMETRICW metrics{};
    EXPECT_TRUE(GetTextMetricsW(dc, &metrics));
    EXPECT_GE(metrics.tmHeight, MulDiv(11, effective, 96));
    wchar_t text[512]{};
    int length = GetWindowTextW(child, text, 512);
    EXPECT_GT(length, 0);
    wchar_t type[32]{};
    GetClassNameW(child, type, std::size(type));
    const bool combo = lstrcmpW(type, L"ComboBox") == 0;
    const bool toggle =
        (GetWindowLongW(child, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX &&
        lstrcmpW(type, L"Button") == 0;
    const int width =
        bounds.right - bounds.left - (combo ? MulDiv(24, effective, 96) : 0);
    RECT ink{0, 0, width, 0};
    DrawTextW(dc, text, length, &ink,
              DT_CALCRECT | DT_NOPREFIX |
                  (id == kHint || (id >= 3070 && id < 3080) ? DT_WORDBREAK
                                                            : DT_SINGLELINE));
    if (!toggle) {
      EXPECT_LE(ink.right, width);
    }
    EXPECT_LE(ink.bottom, bounds.bottom - bounds.top);
    SelectObject(dc, old);
    ReleaseDC(child, dc);
  }
}

void CheckSharingBar() {
  HWND bar = CreateDialogW(GetModuleHandleW(nullptr),
                           MAKEINTRESOURCEW(IDD_DISCONNECT), nullptr, nullptr);
  ASSERT_TRUE(bar);
  auto& manual = ManualControl::Get();
  manual.Bind(base::BindRepeating([](bool) {}));
  ASSERT_TRUE(LayoutSharingBar(bar, true, 1200, 96));
  HWND pause = GetDlgItem(bar, IDC_WRD_SHARING_PAUSE);
  ASSERT_TRUE(pause);
  EXPECT_FALSE(HandlePauseCommand(bar, true, IDC_WRD_SHARING_PAUSE,
                                  reinterpret_cast<LPARAM>(pause)));
  EXPECT_FALSE(manual.paused());
  manual.Toggle();
  ASSERT_TRUE(LayoutSharingBar(bar, false, 1200, 96));
  wchar_t paused_label[128]{};
  GetDlgItemTextW(bar, IDC_WRD_SHARING_HEADING, paused_label, std::size(paused_label));
  EXPECT_STREQ(paused_label, l10n::Wide(l10n::Id::kSharingPaused));
  ASSERT_TRUE(LayoutSharingBar(bar, true, 1200, 96));
  GetWindowTextW(pause, paused_label, std::size(paused_label));
  EXPECT_STREQ(paused_label, l10n::Wide(l10n::Id::kResumeRemote));
  manual.Bind({});
  for (int dpi : {96, 144, 192}) {
    base::win::ScopedGDIObject<HFONT> font(CreateFontW(
        -MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, 0, L"Microsoft YaHei UI"));
    EXPECT_TRUE(font.is_valid());
    for (HWND child = GetWindow(bar, GW_CHILD); child;
         child = GetWindow(child, GW_HWNDNEXT)) {
      SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font.get()), 0);
    }
    for (int work : {1200, 280}) {
      int height = 0;
      for (bool expanded : {false, true, false}) {
        const int width = MulDiv(work, dpi, 96);
        EXPECT_TRUE(LayoutSharingBar(bar, expanded, width, dpi));
        RECT bounds;
        EXPECT_TRUE(GetClientRect(bar, &bounds));
        EXPECT_LE(bounds.right, width);
        if (!height) {
          height = bounds.bottom;
          printf("Sharing bar DPI %d work %d: %ld x %ld\n", dpi, work,
                 bounds.right, bounds.bottom);
          if (work == 1200) {
            EXPECT_LE(height, MulDiv(44, dpi, 96));
          }
        }
        EXPECT_TRUE(expanded ? bounds.bottom > height
                             : bounds.bottom == height);
        std::vector<RECT> occupied;
        for (HWND item = GetWindow(bar, GW_CHILD); item;
             item = GetWindow(item, GW_HWNDNEXT)) {
          const int id = GetDlgCtrlID(item);
          const bool visible = GetWindowLongW(item, GWL_STYLE) & WS_VISIBLE;
          EXPECT_EQ(visible, expanded || (id != IDC_DISCONNECT_SHARINGWITH &&
                                  id != IDC_WRD_SHARING_PAUSE));
          if (!visible) {
            continue;
          }
          RECT rect, overlap;
          EXPECT_TRUE(GetWindowRect(item, &rect));
          MapWindowPoints(HWND_DESKTOP, bar, reinterpret_cast<POINT*>(&rect),
                          2);
          EXPECT_TRUE(IntersectRect(&overlap, &rect, &bounds));
          EXPECT_TRUE(EqualRect(&overlap, &rect));
          for (const auto& other : occupied) {
            EXPECT_TRUE(!IntersectRect(&overlap, &rect, &other));
          }
          occupied.push_back(rect);
          if (id == IDC_WRD_SHARING_ICON) {
            continue;
          }
#ifdef IDC_TOGGLE_ALIGNMENT
          if (id == IDC_TOGGLE_ALIGNMENT) {
            continue;
          }
#endif
          wchar_t text[256]{};
          EXPECT_TRUE(GetWindowTextW(item, text, std::size(text)));
          base::win::ScopedGetDC dc(item);
          base::win::ScopedSelectObject selected(dc, font.get());
          RECT measured = rect;
          const bool label =
              id == IDC_DISCONNECT_SHARINGWITH || id == IDC_WRD_SHARING_HEADING;
          DrawTextW(dc, text, -1, &measured,
                    DT_CALCRECT | DT_NOPREFIX |
                        (label ? DT_WORDBREAK : DT_SINGLELINE));
          EXPECT_LE(measured.bottom, rect.bottom);
          EXPECT_LE(measured.right, rect.right);
        }
      }
    }
    for (HWND child = GetWindow(bar, GW_CHILD); child;
         child = GetWindow(child, GW_HWNDNEXT)) {
      SendMessageW(child, WM_SETFONT, 0, 0);
    }
  }
  DestroyWindow(bar);
}

void CheckDialog(l10n::Language language, bool save) {
  std::fprintf(stderr, "Windows settings language=%d save=%d\n",
               static_cast<int>(language), save);
  EXPECT_TRUE(l10n::SetLanguage(language));
  const auto before = prefs::Read().values;
  support::ShowWinSettings(nullptr);
  HWND window = GetParent(GetFocus());
  ASSERT_TRUE(window);
  auto item = [&](int id) { return GetDlgItem(window, id); };
  EXPECT_EQ(GetFocus(), item(kPage));
  EXPECT_TRUE(!IsWindowEnabled(item(IDOK)));
  for (int page = 0; page < 4; ++page) {
    EXPECT_EQ(GetFocus(), item(kPage + page));
    EXPECT_EQ(IsDlgButtonChecked(window, kPage + page),
              static_cast<UINT>(BST_CHECKED));
    Key(VK_TAB);
    for (int dpi : {96, 120, 144, 192, 288, 120, 96}) {
      CheckLayout(window, dpi);
    }
    const int count = page == 3 ? 0 : page == 2 ? 2 : 4;
    for (int i = 0; i < count; ++i) {
      HWND field = item(kField + i);
      ASSERT_TRUE(field);
      if (i == 2 && page != 0) {
        EXPECT_TRUE(!IsWindowEnabled(field));
        continue;
      }
      EXPECT_EQ(GetFocus(), field);
      if (page == 0 && i == 3) {
        const int original = Button_GetCheck(field);
        Key(VK_SPACE);
        EXPECT_NE(Button_GetCheck(field), original);
        Key(VK_SPACE);
        EXPECT_EQ(Button_GetCheck(field), original);
      }
      if (page == 1 && i == 0) {
        EXPECT_EQ(ComboBox_GetCount(field), 4);
        Key(VK_END);
        EXPECT_EQ(ComboBox_GetCurSel(field), prefs::kPreferVP9);
        wchar_t hint[256]{};
        EXPECT_TRUE(GetDlgItemTextW(window, 3070, hint, std::size(hint)));
        EXPECT_STREQ(hint, l10n::Wide(l10n::Id::kPrefVP9Note));
        CheckLayout(window, 144);
      }
      if (page == 0 && i == 1) {
        EXPECT_EQ(ComboBox_GetCount(field), 4);
        Key(VK_END);
        if (before[prefs::kReminder] == prefs::kUnlimitedReminder)
          Key(VK_UP);
        EXPECT_TRUE(IsWindowEnabled(item(IDOK)));
        wchar_t hint[256]{};
        EXPECT_TRUE(GetDlgItemTextW(window, 3071, hint, std::size(hint)));
        const auto note = before[prefs::kReminder] == prefs::kUnlimitedReminder
                              ? l10n::Id::kPrefTimeout60
                              : l10n::Id::kPrefUnlimitedNote;
        EXPECT_STREQ(hint, l10n::Wide(note));
        CheckLayout(window, 144);
      }
      Key(VK_TAB);
    }
    EXPECT_EQ(GetFocus(), item(IDCANCEL));
    if (page != 3) {
      Key(VK_TAB);
      EXPECT_EQ(GetFocus(), item(IDOK));
    } else {
      EXPECT_TRUE(!IsWindowEnabled(item(IDOK)));
    }
    Key(VK_TAB);
    EXPECT_EQ(GetFocus(), item(kPage + page));
    Key(VK_RIGHT);
  }
  EXPECT_EQ(GetFocus(), item(kPage));
  const int reminder = before[prefs::kReminder] == prefs::kUnlimitedReminder
                           ? 2 : prefs::kUnlimitedReminder;
  EXPECT_EQ(ComboBox_GetCurSel(item(kField + 1)), reminder);
  Key(VK_TAB, true);
  EXPECT_EQ(GetFocus(), item(IDOK));
  Key(save ? VK_RETURN : VK_ESCAPE);
  EXPECT_TRUE(!IsWindow(window));
  auto expected = before;
  if (save) {
    expected[prefs::kReminder] = reminder;
    expected[prefs::kCodec] = prefs::kPreferVP9;
  }
  EXPECT_TRUE(prefs::Read().values == expected);
}
}  // namespace

TEST(WindowsSettingsTest, KeyboardDpiAndSharingBar) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  ASSERT_TRUE(profile.CreateUniqueTempDir());
  ASSERT_TRUE(
      base::PathService::Override(base::DIR_LOCAL_APP_DATA, profile.GetPath()));
  for (auto language : {l10n::Language::kChinese, l10n::Language::kEnglish}) {
    CheckDialog(language, false);
    CheckDialog(language, true);
    CheckSharingBar();
  }
  puts(
      "PASS Windows settings DPI round trips, keyboard navigation, discard and "
      "save");
}
