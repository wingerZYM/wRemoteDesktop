#include "remote_desktop/app/mac/launch_options.h"

#include "base/command_line.h"
#include "remote_desktop/app/shell.h"

namespace remote_desktop {

std::optional<MacLaunchOptions> ParseMacLaunch(const base::CommandLine& args,
                                               MacRole initial) {
  const auto role = args.GetSwitchValueASCII("role");
  const bool fixed = args.HasSwitch("role");
  const bool child = args.HasSwitch("desktop-session");
  const bool viewer = args.HasSwitch("viewer-session");
  const bool probe = args.HasSwitch("first-frame");
  const bool permissions = args.HasSwitch("check-permissions");
  if ((fixed && role != "host" && role != "viewer") ||
      (viewer && (fixed || child)) || (probe && role == "host") ||
      (permissions && (child || viewer || probe || role == "viewer"))) {
    return std::nullopt;
  }

  // Existing macOS clients used --desktop-session alone for Host and
  // --viewer-session for Viewer. All new children carry their role.
  if (viewer || probe) {
    initial = MacRole::kViewer;
  } else if (fixed || child) {
    initial = role == "viewer" ? MacRole::kViewer : MacRole::kHost;
  }
  return MacLaunchOptions{initial, child || viewer, probe, permissions};
}

std::vector<std::string> MacSessionArguments(bool host) {
  std::vector<std::string> args{"--desktop-session",
                                host ? "--role=host" : "--role=viewer"};
  const auto option = SessionSignalingArgument();
  if (!option.empty()) {
    args.push_back(option);
  }
  const auto* cli = base::CommandLine::ForCurrentProcess();
  if (host) {
    const auto scale = cli->GetSwitchValueASCII("wrd-viewport-scale");
    if (scale == "auto" || scale == "fit" || scale == "native") {
      args.push_back("--wrd-viewport-scale=" + scale);
    }
  } else if (cli->GetSwitchValueASCII("viewer-video-codec") == "h264") {
    args.push_back("--viewer-video-codec=h264");
  }
  for (auto& arg : SessionVideoArguments(host))
    args.push_back(arg);
  return args;
}

}  // namespace remote_desktop
