#include "remote_desktop/viewer/win/viewer_menu.h"

#include <imm.h>

#include <cstdio>
#include <string>
#include <thread>

#include "testing/gtest/include/gtest/gtest.h"

namespace {

// An outer pump turn represents a chance to deliver a new decoded frame.
// WM_PAINT by itself is insufficient: a modal menu also paints stale frames.
struct MenuProbe {
  bool active = false;
  int paints = 0;
  UINT command = 0;

  static LRESULT CALLBACK Proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
      auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(window, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* probe =
        reinterpret_cast<MenuProbe*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (probe) {
      if (msg == WM_INITMENUPOPUP) {
        probe->active = true;
      }
      if (msg == WM_EXITMENULOOP) {
        probe->active = false;
      }
      if (msg == WM_PAINT && probe->active) {
        ++probe->paints;
      }
      if (msg == WM_COMMAND) {
        probe->command = LOWORD(wp);
      }
      if (msg == WM_TIMER) {
        KillTimer(window, wp);
        EndMenu();  // Bound a regression to a modal loop.
        return 0;
      }
    }
    return DefWindowProcW(window, msg, wp, lp);
  }
};

void Pump() {
  MSG message;
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
}

class ViewerMenuTest : public testing::Test {
 protected:
  void SetUp() override {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = MenuProbe::Proc;
    cls.lpszClassName = L"wRDMenuTest";
    ASSERT_TRUE(RegisterClassW(&cls));
    window_ = CreateWindowW(cls.lpszClassName, L"Test",
                            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 480, 300,
                            nullptr, nullptr, cls.hInstance, &probe_);
    ASSERT_TRUE(window_);
    HMENU bar = CreateMenu();
    HMENU menu = CreatePopupMenu();
    ASSERT_TRUE(AppendMenuW(menu, MF_STRING, 801, L"Information"));
    ASSERT_TRUE(AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(menu),
                            L"&Tools"));
    ASSERT_TRUE(remote_desktop::InstallViewerMenu(window_, bar));
    DrawMenuBar(window_);
    Pump();
  }

  void TearDown() override {
    if (window_) {
      KillTimer(window_, 1);
      if (probe_.active) {
        EndMenu();
      }
      DestroyWindow(window_);
    }
    UnregisterClassW(L"wRDMenuTest", GetModuleHandleW(nullptr));
  }

  MenuProbe probe_;
  HWND window_ = nullptr;
};

TEST_F(ViewerMenuTest, OuterPumpPaintsWhileOpenAndKeyboardStillSelects) {
  ASSERT_TRUE(SetTimer(window_, 1, 1500, nullptr));
  ASSERT_TRUE(PostMessageW(window_, WM_SYSCOMMAND, SC_KEYMENU, L'T'));
  Pump();
  ASSERT_TRUE(probe_.active);
  for (int i = 0; i < 3; ++i) {
    const int before = probe_.paints;
    InvalidateRect(window_, nullptr, FALSE);
    Pump();
    ASSERT_TRUE(probe_.active);
    EXPECT_GT(probe_.paints, before);
  }
  MENUBARINFO info{sizeof(info)};
  ASSERT_TRUE(GetMenuBarInfo(window_, OBJID_MENU, 1, &info));
  ASSERT_TRUE(info.hwndMenu);
  EXPECT_EQ(GetFocus(), info.hwndMenu);
  ASSERT_TRUE(PostMessageW(info.hwndMenu, WM_KEYDOWN, VK_RETURN, 1));
  Pump();
  EXPECT_FALSE(probe_.active);
  EXPECT_EQ(801u, probe_.command);
}

}  // namespace

// Keep the invisible desktop for the whole run, including --gtest_repeat.
// Never switch the interactive desktop or inject global input.
int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  const auto name = L"wRDMenu-" + std::to_wstring(GetCurrentProcessId());
  HDESK desktop =
      CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  if (!desktop) {
    return 1;
  }
  int result = 1;
  // The UI thread must release its desktop (including implicit system
  // windows) before the owner closes the handle.
  std::thread ui([&] {
    if (!SetThreadDesktop(desktop)) {
      std::fprintf(stderr, "SetThreadDesktop failed (%lu)\n", GetLastError());
      return;
    }
    // This test uses menu navigation only. Do not create an IME helper
    // window that can keep the private desktop open after the last test.
    ImmDisableIME(GetCurrentThreadId());
    result = RUN_ALL_TESTS();
  });
  ui.join();
  if (!CloseDesktop(desktop)) {
    std::fprintf(stderr, "CloseDesktop failed (%lu)\n", GetLastError());
    return 1;
  }
  return result;
}
