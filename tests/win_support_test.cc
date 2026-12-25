#include <windows.h>

#include <atomic>
#include <string>

#include "base/at_exit.h"
#include "base/base_paths_win.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/support/ui.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
namespace ds = remote_desktop::diagnostics;
namespace support = remote_desktop::support;
namespace l10n = remote_desktop::l10n;

constexpr int kDetails = 10;
constexpr int kMore = 32;
constexpr int kRouteLabel = 100;
constexpr int kRouteValue = 101;

// Only observe the test process's own support window thread. Count writes,
// not paints, which the compositor may merge differently on each machine.
std::atomic<int> label_writes{0};
std::atomic<int> detail_writes{0};
std::atomic<int> layout_calls{0};
LRESULT CALLBACK CountUpdates(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION) {
    const auto& msg = *reinterpret_cast<const CWPSTRUCT*>(lp);
    const int id = GetDlgCtrlID(msg.hwnd);
    if (msg.message == WM_SETTEXT && id == kRouteLabel) {
      ++label_writes;
    }
    if (msg.message == WM_SETTEXT && id == kDetails) {
      ++detail_writes;
    }
    if (msg.message == WM_WINDOWPOSCHANGING && id == kRouteLabel) {
      ++layout_calls;
    }
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

std::wstring Text(HWND control) {
  std::wstring result(GetWindowTextLengthW(control) + 1, L'\0');
  result.resize(
      GetWindowTextW(control, result.data(), static_cast<int>(result.size())));
  return result;
}

class ConnectionWindowTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(profile_.CreateUniqueTempDir());
    ASSERT_TRUE(base::PathService::Override(base::DIR_LOCAL_APP_DATA,
                                            profile_.GetPath()));
    ASSERT_TRUE(l10n::SetLanguage(l10n::Language::kEnglish));
    ds::Begin(false);
    ds::Observe("FIRST_FRAME");
    ds::Observe("ICE_SELECTED local=relay remote=relay transport=tcp");
    ASSERT_TRUE(support::HandleWinCommand(
        nullptr, static_cast<unsigned>(support::Command::kConnection)));
    for (int i = 0; i < 500 && !window_; ++i) {
      HWND candidate = nullptr;
      while ((candidate =
                  FindWindowExW(nullptr, candidate, L"wRD.Support", nullptr))) {
        DWORD pid = 0;
        const DWORD thread = GetWindowThreadProcessId(candidate, &pid);
        if (pid == GetCurrentProcessId() && IsWindowVisible(candidate) &&
            GetDlgItem(candidate, kRouteLabel)) {
          window_ = candidate;
          hook_ =
              SetWindowsHookExW(WH_CALLWNDPROC, CountUpdates, nullptr, thread);
          break;
        }
      }
      if (!window_) {
        Sleep(10);
      }
    }
    ASSERT_TRUE(window_);
    ASSERT_TRUE(hook_);
    details_ = GetDlgItem(window_, kDetails);
    ASSERT_TRUE(details_);
  }
  void TearDown() override {
    if (hook_) {
      UnhookWindowsHookEx(hook_);
    }
    support::CloseWinWindows(nullptr);
    ds::End(true);
  }
  void Tick() {
    label_writes = detail_writes = layout_calls = 0;
    SendMessageW(window_, WM_TIMER, 1, 0);
    EXPECT_EQ(0, label_writes.load());
    EXPECT_EQ(0, layout_calls.load());
  }
  void Toggle() { SendMessageW(GetDlgItem(window_, kMore), BM_CLICK, 0, 0); }

  base::AtExitManager exit_;
  base::ScopedTempDir profile_;
  HWND window_ = nullptr;
  HWND details_ = nullptr;
  HHOOK hook_ = nullptr;
};

TEST_F(ConnectionWindowTest, RefreshOnlyChangedFieldsAndKeepReadingPosition) {
  HWND route = GetDlgItem(window_, kRouteValue);
  const auto relay = Text(route);
  ASSERT_FALSE(relay.empty());
  ASSERT_FALSE(IsWindowVisible(details_));
  ds::Observe("ICE_SELECTED local=host remote=host transport=udp");
  Tick();
  EXPECT_NE(relay, Text(route));
  EXPECT_EQ(0, detail_writes.load());

  Toggle();
  ASSERT_TRUE(IsWindowVisible(details_));
  const auto before = Text(details_);
  ASSERT_NE(std::wstring::npos, before.find(L"udp"));
  SendMessageW(details_, EM_SETSEL, 8, 14);
  SendMessageW(details_, EM_LINESCROLL, 0, 3);
  const auto first = SendMessageW(details_, EM_GETFIRSTVISIBLELINE, 0, 0);
  ASSERT_GT(first, 0);
  ds::Observe("ICE_SELECTED local=relay remote=relay transport=tcp");
  Tick();
  EXPECT_EQ(1, detail_writes.load());
  EXPECT_EQ(relay, Text(route));
  EXPECT_NE(std::wstring::npos, Text(details_).find(L"tcp"));
  EXPECT_EQ(MAKELONG(8, 14), SendMessageW(details_, EM_GETSEL, 0, 0));
  EXPECT_EQ(first, SendMessageW(details_, EM_GETFIRSTVISIBLELINE, 0, 0));

  ds::End(true);
  Tick();
  Tick();
  EXPECT_EQ(0, detail_writes.load());
  Toggle();
  const auto label = Text(GetDlgItem(window_, kRouteLabel));
  ASSERT_TRUE(l10n::SetLanguage(l10n::Language::kChinese));
  SendMessageW(window_, WM_TIMER, 1, 0);
  EXPECT_NE(label, Text(GetDlgItem(window_, kRouteLabel)));
  EXPECT_FALSE(IsWindowVisible(details_));
  Toggle();
  EXPECT_TRUE(IsWindowVisible(details_));
  EXPECT_NE(before, Text(details_));
}
}  // namespace
