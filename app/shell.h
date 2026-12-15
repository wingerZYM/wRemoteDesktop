#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "build/build_config.h"

namespace base {
class CommandLine;
}

namespace remote_desktop {

// Use the same role-specific allowlist for native launchers on all platforms.
void AppendSessionVideoSwitches(const base::CommandLine& source,
                                bool host,
                                base::CommandLine& child);

#if BUILDFLAG(IS_POSIX)
// A single argv element for native session launchers. Empty means no override.
std::string SessionSignalingArgument();
std::vector<std::string> SessionVideoArguments(bool host);
#endif

// Invitation feedback for platforms with a window-only Viewer.
const char* InvitationStatus(std::string_view invitation);

}  // namespace remote_desktop
