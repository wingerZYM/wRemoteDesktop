#pragma once

#import <AppKit/AppKit.h>

NSAlert* WRDSharingPrompt(id target, SEL cancel, SEL accept);
void WRDLayoutSharingBar(NSWindow* window,
                         NSButton* stop,
                         NSButton* alignment,
                         void (^updateAlignment)() = nil,
                         CGFloat maxWidth = 0);
