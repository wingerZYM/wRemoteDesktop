// The production Win32 launcher owns the controls, timers, pipe and Job.
// Only the session child is replaced.
#include <windows.h>
#include <string>

#include "remote_desktop/host/host.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {
int RunViewer(std::string) { return 2; }

int RunHost() {
  if (GetEnvironmentVariableW(L"WRD_TEST_HOST_CHAT_FAILURE", nullptr, 0)) {
    Status("CONNECTED");
    Status("CHAT_READY 3");
    Status("HOST_ERROR");
    // Stay alive until the launcher closes its pipe. Finished() must not be
    // what clears the unread count in this regression.
    char command;
    DWORD bytes;
    ReadFile(GetStdHandle(STD_INPUT_HANDLE), &command, 1, &bytes, nullptr);
    return 1;
  }
  Sleep(INFINITE);
  return 0;
}
}  // namespace remote_desktop
