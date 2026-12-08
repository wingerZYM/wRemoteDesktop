#pragma once

#include <string>
#include <string_view>

#include "build/build_config.h"

namespace remote_desktop {

#if BUILDFLAG(IS_POSIX)
// A single argv element for native session launchers. Empty means no override.
std::string SessionSignalingArgument();
#endif

// Invitation feedback for platforms with a window-only Viewer.
const char* InvitationStatus(std::string_view invitation);

}  // namespace remote_desktop
