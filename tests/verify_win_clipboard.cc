#include <windows.h>

#include <cstdio>
#include <string>
#include <string_view>

#include "base/at_exit.h"
#include "base/functional/bind.h"
#include "remote_desktop/viewer/text_clipboard.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {

void PumpUpdates() {
  // WM_CLIPBOARDUPDATE is posted asynchronously, including after a remote
  // write.
  const ULONGLONG end = GetTickCount64() + 250;
  while (GetTickCount64() < end) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }
}

void Copy(HWND edit, const wchar_t* text) {
  SetWindowTextW(edit, text);
  SendMessageW(edit, EM_SETSEL, 0, -1);
  SendMessageW(edit, WM_COPY, 0, 0);
}

bool CheckClipboard(HWND edit) {
  constexpr wchar_t kNative[] = L"中文 🐧\r\n第二行";
  constexpr char kWire[] = "中文 🐧\n第二行";
  int calls = 0;
  bool matches = true;
  auto on_copy = base::BindRepeating(
      [](int* count, bool* match, std::string_view text) {
        ++*count;
        *match &= text == "中文 🐧\n第二行";
      },
      &calls, &matches);
  Copy(edit, L"before connection");
  auto clipboard = remote_desktop::TextClipboard::Create(on_copy);
  PumpUpdates();
  if (calls != 0) {
    return false;
  }

  clipboard->Write(kWire);
  PumpUpdates();
  SetWindowTextW(edit, L"");
  SendMessageW(edit, WM_PASTE, 0, 0);
  wchar_t pasted[128]{};
  GetWindowTextW(edit, pasted, 128);
  if (calls || std::wstring_view(pasted) != kNative) {
    return false;
  }

  Copy(edit, kNative);
  PumpUpdates();
  if (calls != 1 || !matches) {
    return false;
  }

  clipboard.reset();
  Copy(edit, L"after disconnect");
  PumpUpdates();
  clipboard = remote_desktop::TextClipboard::Create(on_copy);
  PumpUpdates();
  if (calls != 1) {
    return false;
  }
  Copy(edit, kNative);
  PumpUpdates();
  return calls == 2 && matches;
}

}  // namespace

TEST(WindowsClipboardTest, UnicodeEchoAndReconnect) {
  base::AtExitManager exit;
  HWND edit = CreateWindowW(L"EDIT", L"", WS_POPUP | ES_MULTILINE, 0, 0, 160,
                            100, nullptr, nullptr, nullptr, nullptr);
  ASSERT_TRUE(edit);
  EXPECT_TRUE(CheckClipboard(edit));
  DestroyWindow(edit);
}
