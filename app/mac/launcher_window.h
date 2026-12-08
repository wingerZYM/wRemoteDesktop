#pragma once

#import <AppKit/AppKit.h>

// Native traffic lights, window dragging and the app menu stay under AppKit's
// control. The accessory and content view use the same metrics for both roles.
@interface WRDLauncherWindow : NSWindow
- (instancetype)initForHost:(BOOL)host;
- (void)refreshTitle;
@end

namespace remote_desktop {
NSColor* LauncherAccent();
NSButton* LauncherButton(NSString* title, id target, SEL action, bool primary);
CGFloat LauncherButtonWidth(NSButton* button);
void StyleLauncherStatus(NSTextField* label);
}  // namespace remote_desktop
