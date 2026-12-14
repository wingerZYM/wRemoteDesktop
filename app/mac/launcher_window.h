#pragma once

#import <AppKit/AppKit.h>

@interface WRDLauncherWindow : NSWindow
- (instancetype)init;
- (void)setSessionStatus:(NSString*)status;
@end

namespace remote_desktop {
NSView* LauncherCard(NSRect rect, bool host);
NSColor* LauncherAccent(bool host);
NSButton* LauncherButton(NSString* title, id target, SEL action, bool primary);
}  // namespace remote_desktop
