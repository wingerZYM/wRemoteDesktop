#pragma once

namespace remote_desktop {
// An explicit --role opens just that role. The default home starts no session.
int RunLinuxLauncher(bool start_host, bool fixed_role);
}  // namespace remote_desktop
