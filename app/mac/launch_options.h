#pragma once

#include <optional>
#include <string>
#include <vector>

#include "remote_desktop/app/mac/launcher.h"

namespace base {
class CommandLine;
}

namespace remote_desktop {

struct MacLaunchOptions {
  MacRole role;
  bool session;
  bool first_frame;
  bool check_permissions;
};

std::optional<MacLaunchOptions> ParseMacLaunch(const base::CommandLine& args,
                                               MacRole initial);
std::vector<std::string> MacSessionArguments(bool host);

}  // namespace remote_desktop
