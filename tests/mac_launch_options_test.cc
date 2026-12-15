// Exercise the exact routing code on Linux builders as well as on macOS.
#include <cstdio>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "remote_desktop/app/mac/launch_options.h"

int main(int argc, char** argv) {
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  using remote_desktop::MacRole;
  using remote_desktop::MacSessionArguments;
  using remote_desktop::ParseMacLaunch;
  auto parse = [](base::CommandLine::StringVector flags) {
    flags.insert(flags.begin(), "wRemoteDesktop");
    return ParseMacLaunch(base::CommandLine(flags), MacRole::kHome);
  };
  CHECK(parse({})->role == MacRole::kHome && !parse({})->session);
  CHECK(parse({"--role=host"})->role == MacRole::kHost);
  CHECK(parse({"--role=viewer"})->role == MacRole::kViewer);
  CHECK(!parse({"--role=host"})->session && !parse({"--role=viewer"})->session);
  CHECK(parse({"--check-permissions"})->check_permissions);
  CHECK(!parse({"--role=bogus"}));
  CHECK(!parse({"--role=host", "--first-frame"}));
  CHECK(!parse({"--desktop-session", "--check-permissions"}));
  CHECK(!parse({"--role=viewer", "--check-permissions"}));
  CHECK(!parse({"--desktop-session", "--viewer-session"}));
  CHECK(!parse({"--viewer-session", "--role=host"}));
  CHECK(parse({"--desktop-session"})->role == MacRole::kHost);
  CHECK(parse({"--viewer-session"})->role == MacRole::kViewer);
  auto probe = parse({"--first-frame"});
  CHECK(probe->role == MacRole::kViewer && probe->first_frame &&
        !probe->session);
  auto* args = base::CommandLine::ForCurrentProcess();
  args->AppendSwitchASCII("signaling-config", "/tmp/profile A");
  args->AppendSwitchASCII("viewer-video-codec", "h264");
  args->AppendSwitchASCII("wrd-viewport-scale", "fit");
  args->AppendArg("123456789012");
  auto host = MacSessionArguments(true);
  auto viewer = MacSessionArguments(false);
  CHECK(host == std::vector<std::string>({"--desktop-session", "--role=host",
                                          "--signaling-config=/tmp/profile A",
                                          "--wrd-viewport-scale=fit"}));
  CHECK(viewer ==
        std::vector<std::string>({"--desktop-session", "--role=viewer",
                                  "--signaling-config=/tmp/profile A",
                                  "--viewer-video-codec=h264"}));
  CHECK(parse(host)->session && parse(host)->role == MacRole::kHost);
  CHECK(parse(viewer)->session && parse(viewer)->role == MacRole::kViewer);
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
  CHECK(MacSessionArguments(true) == host);
  CHECK(MacSessionArguments(false) == viewer);
  args->AppendSwitchASCII("signaling-server", "local.test:443");
  for (bool is_host : {true, false}) {
    CHECK(MacSessionArguments(is_host).at(2) ==
          "--signaling-server=local.test:443");
  }
  std::puts(
      "PASS macOS role dispatch, legacy sessions, probes and filtered child "
      "arguments");
}
