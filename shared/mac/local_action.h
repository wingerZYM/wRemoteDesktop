#pragma once

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

namespace remote_desktop {
// The remoting injector posts Quartz events from its own process. As in
// Chromium's LocalMouseInputMonitorMac, hardware events have source PID zero.
inline bool IsLocalMacAction(NSEvent* event) {
  switch (event.type) {
    case NSEventTypeLeftMouseDown:
    case NSEventTypeLeftMouseUp:
    case NSEventTypeKeyDown:
    case NSEventTypeKeyUp:
      return event.CGEvent &&
             CGEventGetIntegerValueField(event.CGEvent,
                                         kCGEventSourceUnixProcessID) == 0;
    default:
      return false;
  }
}
}  // namespace remote_desktop
