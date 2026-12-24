// Test-only child of the native Win32 launcher. The production parent owns
// the pipes, Job, deadlines and controls throughout the regression.
#include <windows.h>

#include "remote_desktop/shared/win/resource_ids.h"
#include "remote_desktop/viewer/viewer.h"  // nogncheck: test implementation.

namespace remote_desktop {
namespace {
// No desktop capture or network connection. The native launcher must find this
// child by PID and only enable chat if its menu advertises the command.
LRESULT CALLBACK TestWindow(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_COMMAND && LOWORD(wp) == IDM_WRD_VIEWER_CHAT) {
    SetWindowTextW(hwnd, L"Chat requested");
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND CreateTestWindow(bool chat) {
  WNDCLASSW cls{};
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.lpfnWndProc = TestWindow;
  cls.lpszClassName = WRD_VIEWER_WINDOW_CLASS;
  if (!RegisterClassW(&cls)) {
    return nullptr;
  }
  HMENU menu = CreateMenu();
  if (chat) {
    AppendMenuW(menu, MF_STRING, IDM_WRD_VIEWER_CHAT, L"Chat");
  }
  return CreateWindowW(cls.lpszClassName, L"Viewer fixture",
                       WS_OVERLAPPEDWINDOW, 0, 0, 320, 200, nullptr, menu,
                       cls.hInstance, nullptr);
}
}  // namespace

int RunHost() {
  return 2;
}

int RunViewer(std::string invitation) {
  std::string events = "REQUESTING\nCONSENT_REQUIRED\n";
  if (invitation == "222222222222") {
    events += "CONNECTED\nFIRST_FRAME 640x480\n";
  } else if (invitation == "333333333333") {
    events += "CONSENT_DECLINED\nUNREACHABLE\n";
  } else if (invitation == "444444444444") {
    events += "CONNECTED\nFIRST_FRAME 1280x720\n";
  } else if (invitation == "666666666666") {
    // The Host can stop after a frame and close the transport before exit.
    events += "CONSENT_ACCEPTED\nCONNECTED\nFIRST_FRAME 1280x720\n"
              "CONNECTION_FAILED\n";
  } else if (invitation == "555555555555") {
    // Exercise the real 60-second startup deadline and 8-second Job deadline.
    Sleep(INFINITE);
  } else if (invitation != "111111111111") {
    return 2;
  }
  HWND desktop = nullptr;
  if (events.find("FIRST_FRAME") != std::string::npos) {
    desktop = CreateTestWindow(invitation == "222222222222");
    if (!desktop) {
      return 2;
    }
  }
  DWORD bytes;
  HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!WriteFile(output, events.data(), events.size(), &bytes, nullptr) ||
      bytes != events.size()) {
    return 2;
  }
  if (invitation == "666666666666") {
    DestroyWindow(desktop);
    return 0;
  }
  if (invitation != "333333333333") {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    while (PeekNamedPipe(input, nullptr, 0, nullptr, &bytes, nullptr) &&
           !bytes) {
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        DispatchMessageW(&msg);
      }
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
    }
    if (desktop) {
      DestroyWindow(desktop);
    }
    constexpr char late[] = "CONNECTED\nUNREACHABLE\n";
    WriteFile(output, late, sizeof(late) - 1, &bytes, nullptr);
  }
  return 1;
}

}  // namespace remote_desktop
