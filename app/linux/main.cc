#include <signal.h>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "remote_desktop/app/linux/host_app.h"
#include "remote_desktop/app/linux/launcher.h"
#include "remote_desktop/app/linux/viewer_app.h"
#include "remote_desktop/shared/product_version.h"

int main(int argc, char** argv) {
  if (remote_desktop::IsVersionQuery(argc, argv))
    return remote_desktop::PrintProductVersion();

  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  const auto& args = *base::CommandLine::ForCurrentProcess();
  const bool child = args.HasSwitch("desktop-session");
  const bool fixed = args.HasSwitch("role");
  const auto role = args.GetSwitchValueASCII("role");
  // Keep the original Linux session commands for existing integration tools.
  const bool host = args.HasSwitch("host-session");
  const bool viewer = args.HasSwitch("viewer-session");
  const bool probe = args.HasSwitch("first-frame");
  if (((fixed || child) && role != "host" && role != "viewer") ||
      ((host || viewer) && (fixed || child)) ||
      ((host || role == "host") && (viewer || probe)))
    return 2;

  signal(SIGPIPE, SIG_IGN);
  if (host || (child && role == "host"))
    return remote_desktop::RunLinuxHostSession();
  if (viewer || child || probe)
    return remote_desktop::RunLinuxViewerSession(viewer || child);

  return remote_desktop::RunLinuxLauncher(role == "host", fixed);
}
