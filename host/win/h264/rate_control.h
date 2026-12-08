#pragma once

namespace remote_desktop {
// Call at Windows Host startup, before any media worker reads feature flags.
void InitializeWindowsDesktopRateControl();
}  // namespace remote_desktop
