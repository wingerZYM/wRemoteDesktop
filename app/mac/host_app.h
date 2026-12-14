#pragma once

@class NSWindow;

namespace remote_desktop {

int RunMacHostSession();
int PrintMacPermissions();
void ShowMacPermissions(NSWindow* window, void (^recheck)());

}  // namespace remote_desktop
