// AppKit terminates the process from its event loop. Run the native fixture
// in its own process so a crash, a skip and a normal exit all reach GTest.
#include <cstdlib>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/process/launch.h"
#include "testing/gtest/include/gtest/gtest.h"

int RunMacFixture(int argc, char** argv);

void CheckMacFixture() {
  base::LaunchOptions options;
  options.environment["WRD_TEST_MAC_FIXTURE"] = "1";
  auto child =
      base::LaunchProcess(*base::CommandLine::ForCurrentProcess(), options);
  ASSERT_TRUE(child.IsValid());
  int result = -1;
  ASSERT_TRUE(child.WaitForExit(&result));
  if (result == 77) {
    GTEST_SKIP() << "Required macOS session is unavailable";
  }
  EXPECT_EQ(result, 0);
}

int main(int argc, char** argv) {
  if (std::getenv("WRD_TEST_MAC_FIXTURE")) {
    return RunMacFixture(argc, argv);
  }
  testing::InitGoogleTest(&argc, argv);
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  int result = RUN_ALL_TESTS();
  return result == 0 && testing::UnitTest::GetInstance()->skipped_test_count()
             ? 77
             : result;
}
