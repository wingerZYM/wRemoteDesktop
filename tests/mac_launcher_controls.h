#pragma once

#import <AppKit/AppKit.h>

// Follow only the currently visible role. Hidden cards may have controls with
// the same action titles as the active page.
inline NSArray<NSView*>* VisibleControls(NSView* view) {
  auto* result = [NSMutableArray<NSView*> array];
  for (NSView* child in view.subviews) {
    if (child.hidden) {
      continue;
    }
    if ([child isKindOfClass:NSControl.class]) {
      [result addObject:child];
    } else {
      [result addObjectsFromArray:VisibleControls(child)];
    }
  }
  return result;
}
