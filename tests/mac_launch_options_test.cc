// Exercise the exact routing code on Linux builders as well as on macOS.
#include <cstdio>

#include "base/at_exit.h"
#include "base/auto_reset.h"
#include "base/command_line.h"
#include "remote_desktop/app/mac/launch_options.h"
#include "testing/gtest/include/gtest/gtest.h"

TEST(MacLaunchOptionsTest, ValidateRolesAndArguments) {
  base::AtExitManager exit;
  using remote_desktop::MacRole;
  using remote_desktop::MacSessionArguments;
  using remote_desktop::ParseMacLaunch;
  auto parse = [](base::CommandLine::StringVector flags) {
    flags.insert(flags.begin(), "wRemoteDesktop");
    return ParseMacLaunch(base::CommandLine(flags), MacRole::kHome);
  };
  ASSERT_TRUE(parse({})->role == MacRole::kHome && !parse({})->session);
  ASSERT_TRUE(parse({"--role=host"})->role == MacRole::kHost);
  ASSERT_TRUE(parse({"--role=viewer"})->role == MacRole::kViewer);
  ASSERT_TRUE(!parse({"--role=host"})->session &&
              !parse({"--role=viewer"})->session);
  ASSERT_TRUE(parse({"--check-permissions"})->check_permissions);
  ASSERT_TRUE(!parse({"--role=bogus"}));
  ASSERT_TRUE(!parse({"--role=host", "--first-frame"}));
  ASSERT_TRUE(!parse({"--desktop-session", "--check-permissions"}));
  ASSERT_TRUE(!parse({"--role=viewer", "--check-permissions"}));
  ASSERT_TRUE(!parse({"--desktop-session", "--viewer-session"}));
  ASSERT_TRUE(!parse({"--viewer-session", "--role=host"}));
  ASSERT_TRUE(parse({"--desktop-session"})->role == MacRole::kHost);
  ASSERT_TRUE(parse({"--viewer-session"})->role == MacRole::kViewer);
  auto probe = parse({"--first-frame"});
  ASSERT_TRUE(probe->role == MacRole::kViewer && probe->first_frame &&
              !probe->session);
  auto* args = base::CommandLine::ForCurrentProcess();
  base::AutoReset<base::CommandLine> restore(args, *args);
  args->AppendSwitchASCII("signaling-config", "/tmp/profile A");
  args->AppendSwitchASCII("viewer-video-codec", "h264");
  args->AppendSwitchASCII("wrd-viewport-scale", "fit");
  args->AppendArg("123456789012");
  auto host = MacSessionArguments(true);
  auto viewer = MacSessionArguments(false);
  ASSERT_TRUE(host ==
              std::vector<std::string>({"--desktop-session", "--role=host",
                                        "--signaling-config=/tmp/profile A",
                                        "--wrd-viewport-scale=fit"}));
  ASSERT_TRUE(viewer ==
              std::vector<std::string>({"--desktop-session", "--role=viewer",
                                        "--signaling-config=/tmp/profile A",
                                        "--viewer-video-codec=h264"}));
  ASSERT_TRUE(parse(host)->session && parse(host)->role == MacRole::kHost);
  ASSERT_TRUE(parse(viewer)->session &&
              parse(viewer)->role == MacRole::kViewer);
  args->AppendSwitchASCII("wrd-adaptive-video", "observe");
  args->AppendSwitch("wrd-video-size-table");
  args->AppendSwitch("wrd-video-refine");
  args->AppendSwitch("wrd-video-fixed-rate");
  args->AppendSwitch("wrd-video-feedback");
  args->AppendSwitch("wrd-video-fps");
  args->AppendSwitch("wrd-video-resolution");
  args->AppendSwitch("wrd-video-quality");
  args->AppendSwitchASCII("wrd-video-receive-bps", "5500000");
  host.push_back("--wrd-adaptive-video=observe");
  host.push_back("--wrd-video-size-table");
  host.push_back("--wrd-video-refine");
  host.push_back("--wrd-video-fixed-rate");
  host.push_back("--wrd-video-feedback");
  host.push_back("--wrd-video-fps");
  host.push_back("--wrd-video-resolution");
  host.push_back("--wrd-video-quality");
  viewer.push_back("--wrd-video-receive-bps=5500000");
  ASSERT_TRUE(MacSessionArguments(true) == host);
  ASSERT_TRUE(MacSessionArguments(false) == viewer);
  args->AppendSwitchASCII("signaling-server", "local.test:443");
  for (bool is_host : {true, false}) {
    ASSERT_TRUE(MacSessionArguments(is_host).at(2) ==
                "--signaling-server=local.test:443");
  }
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
