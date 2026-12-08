#include <cstdio>
#include <thread>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/run_loop.h"
#include "remote_desktop/host/mac/host_platform.h"
#include "remoting/host/clipboard.h"

int main(int argc, char** argv) {
  base::AtExitManager at_exit;
  base::CommandLine::Init(argc, argv);
  const bool desktop = base::CommandLine::ForCurrentProcess()->HasSwitch("ui");
  auto main_tasks = remote_desktop::CreateMacHostTaskExecutor(desktop);
  bool created = false;
  std::thread network([&] {
    if (base::SingleThreadTaskRunner::HasMainThreadDefault() &&
        base::SingleThreadTaskRunner::GetMainThreadDefault() ==
            main_tasks.task_runner()) {
      // InputInjectorMac constructs the clipboard on the network thread.
      created = remoting::Clipboard::Create() != nullptr;
    }
  });
  network.join();
  base::RunLoop().RunUntilIdle();
  if (!created) {
    std::puts("FAIL Host clipboard initialization: no usable main task runner");
    return 1;
  }
  std::puts("PASS Host clipboard created and destroyed from the network thread");
  return 0;
}
