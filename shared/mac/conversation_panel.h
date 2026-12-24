#pragma once

#import <AppKit/AppKit.h>

#include "base/functional/callback.h"
#include "remote_desktop/shared/upload_dialog.h"

@interface WRDConversationPanel : NSObject
- (instancetype)initWithSendFile:(base::RepeatingClosure)sendFile;
- (instancetype)initForHostWithSendFile:(base::RepeatingClosure)sendFile;
@property(nonatomic, weak) NSWindow* viewerWindow;
- (void)show;
- (void)close;
- (void)refreshCanSendFile:(BOOL)canSend;
- (NSUInteger)unread;
- (BOOL)hasActiveFile;
@end

namespace remote_desktop {
std::unique_ptr<UploadDialog> MakeMacUploadDialog();
}
