#include "remote_desktop/shared/runtime.h"

#include <windows.h>

namespace remote_desktop {
void Status(std::string_view line) {
  std::string record = std::string(line) + "\n";
  DWORD written;
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), record.data(),
            static_cast<DWORD>(record.size()), &written, nullptr);
}
bool StopRequested() {
  DWORD available = 0;
  return !PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr,
                        &available, nullptr) ||
         available != 0;
}
}  // namespace remote_desktop
