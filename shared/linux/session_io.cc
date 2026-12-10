#include <signal.h>
#include <unistd.h>

#include "base/files/file_util.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {

void Status(std::string_view line) {
  diagnostics::Observe(line);
  static base::NoDestructor<base::Lock> output_lock;
  base::AutoLock lock(*output_lock);
  base::WriteFileDescriptor(STDOUT_FILENO, std::string(line) + "\n");
}

namespace {
volatile sig_atomic_t stop_requested = 0;
pid_t launcher_pid = 0;
void StopOnSignal(int) {
  stop_requested = 1;
}
}  // namespace

void WatchSessionLauncher() {
  launcher_pid = getppid();
  struct sigaction action = {};
  action.sa_handler = StopOnSignal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGTERM, &action, nullptr);
}

bool StopRequested() {
  return stop_requested ||
         (launcher_pid && (launcher_pid == 1 || getppid() != launcher_pid));
}
}  // namespace remote_desktop
