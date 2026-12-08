#pragma once

#import <AppKit/AppKit.h>

namespace remote_desktop::l10n {
void InstallMacAppMenu(bool include_edit_menu);
void WatchMacLanguage(NSView* parent, void (^update)());
}  // namespace remote_desktop::l10n
