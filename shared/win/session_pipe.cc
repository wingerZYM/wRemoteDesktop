#include <windows.h>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {
void Status(std::string_view line) {
  diagnostics::Observe(line);
  static base::NoDestructor<base::Lock> output_lock;
  base::AutoLock lock(*output_lock);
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
