// Test-only child of the native Win32 launcher. The production parent owns
// the pipes, Job, deadlines and controls throughout the regression.
#include <windows.h>

#include "remote_desktop/viewer/viewer.h"  // nogncheck: test implementation.

namespace remote_desktop {

int RunViewer(std::string invitation) {
  std::string events = "REQUESTING\nCONSENT_REQUIRED\n";
  if (invitation == "222222222222") {
    events += "CONNECTED\nFIRST_FRAME 640x480\n";
  } else if (invitation == "333333333333") {
    events += "CONSENT_DECLINED\nUNREACHABLE\n";
  } else if (invitation == "444444444444") {
    events += "CONNECTED\nFIRST_FRAME 1280x720\n";
  } else if (invitation == "555555555555") {
    // Exercise the real 60-second startup deadline and 8-second Job deadline.
    Sleep(INFINITE);
  } else if (invitation != "111111111111") {
    return 2;
  }
  DWORD bytes;
  HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!WriteFile(output, events.data(), events.size(), &bytes, nullptr) ||
      bytes != events.size()) {
    return 2;
  }
  if (invitation != "333333333333") {
    char end;
    ReadFile(GetStdHandle(STD_INPUT_HANDLE), &end, 1, &bytes, nullptr);
    constexpr char late[] = "CONNECTED\nUNREACHABLE\n";
    WriteFile(output, late, sizeof(late) - 1, &bytes, nullptr);
  }
  return 1;
}

}  // namespace remote_desktop
