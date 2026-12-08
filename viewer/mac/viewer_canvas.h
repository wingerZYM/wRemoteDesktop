#pragma once

#import <AppKit/AppKit.h>

#include <memory>

#include "base/functional/callback_forward.h"

namespace remoting {
class RemotingClient;
}
namespace webrtc {
class DesktopFrame;
}

@interface WRDCanvas : NSView <NSWindowDelegate, NSApplicationDelegate>
- (void)attach:(remoting::RemotingClient*)client
          quit:(base::RepeatingClosure)quit;
- (void)setDecodedFrame:(std::unique_ptr<webrtc::DesktopFrame>)frame;
- (void)resetDisplay;
- (void)detach;
- (void)updateControls;
- (void)createControls:(NSView*)bar;
@end
