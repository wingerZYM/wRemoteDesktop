#pragma once

#include <windows.h>

namespace remote_desktop {

inline bool InstallViewerMenu(HWND window, HMENU bar) {
  // A modal menu runs inside DispatchMessage and starves the Viewer's
  // outer task loop, including decoded frames and diagnostic samples.
  MENUINFO info{sizeof(info)};
  info.fMask = MIM_STYLE;
  if (!GetMenuInfo(bar, &info)) {
    return false;
  }
  info.dwStyle |= MNS_MODELESS;
  return SetMenuInfo(bar, &info) && SetMenu(window, bar);
}

}  // namespace remote_desktop
