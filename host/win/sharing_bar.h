#pragma once

#include <windows.h>

namespace remote_desktop {
// Use the actual monitor and dialog font unless a test supplies a work area.
bool LayoutSharingBar(HWND dialog, bool expanded, int work_width, int dpi);
}  // namespace remote_desktop
