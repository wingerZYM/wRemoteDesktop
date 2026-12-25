#pragma once
#include <cstddef>
#include "build/build_config.h"
#include <string_view>
#include <string>
#include <vector>

#include "remote_desktop/shared/invitation.h"

namespace remote_desktop {
inline constexpr char kHost[] = "host@remote-desktop.invalid";
inline constexpr char kViewer[] = "viewer@remote-desktop.invalid";
std::string Token(size_t bytes);
bool EqualSecret(std::string_view a, std::string_view b);
std::vector<std::string> LocalAddresses();
bool UseRelayOnly();
void Status(std::string_view line);
void ReportSessionDiagnostics();
bool StopRequested();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_LINUX)
void WatchSessionLauncher();
#endif
}  // namespace remote_desktop
