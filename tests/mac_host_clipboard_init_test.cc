#include <cstdio>
#include <thread>
#include "testing/gtest/include/gtest/gtest.h"

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/run_loop.h"
#include "remote_desktop/host/mac/host_platform.h"
#include "remoting/host/clipboard.h"

TEST(MacClipboardTest, InitializeOnNetworkThread) {
  base::AtExitManager at_exit;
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
  EXPECT_TRUE(created);
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
