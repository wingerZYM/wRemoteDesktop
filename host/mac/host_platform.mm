#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Security/AuthSession.h>

#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/system_audio.h"
#include "remote_desktop/host/session_files.h"
#import "remote_desktop/shared/mac/conversation_panel.h"
#include "base/task/bind_post_task.h"

#include <poll.h>
#include <unistd.h>

#include "base/apple/bundle_locations.h"
#include "base/files/file.h"
#include "base/files/memory_mapped_file.h"
#include "base/functional/bind.h"
#include "base/mac/mac_util.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/host_platform.h"
#include "remote_desktop/host/consent_dialog.h"
#include "base/functional/callback_helpers.h"
#include "remote_desktop/host/mac/host_platform.h"
#import "remote_desktop/host/mac/sharing_ui.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/host/it2me/it2me_confirmation_dialog.h"
#include "remoting/host/it2me/it2me_host.h"
#include "ui/base/resource/resource_bundle.h"

namespace remote_desktop {
bool HasMacGraphicSession() {
  SecuritySessionId id;
  SessionAttributeBits attributes;
  return SessionGetInfo(callerSecuritySession, &id, &attributes) ==
             errSessionSuccess &&
         (attributes & sessionHasGraphicAccess);
}

bool HasMacDesktop() {
  if (!HasMacGraphicSession())
    return false;
  NSDictionary* session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
  NSNumber* uid = session[(__bridge NSString*)kCGSessionUserIDKey];
  return uid && uid.unsignedIntValue == geteuid() &&
         [session[(__bridge NSString*)kCGSessionOnConsoleKey] boolValue] &&
         [session[(__bridge NSString*)kCGSessionLoginDoneKey] boolValue] &&
         ![session[@"CGSSessionScreenIsLocked"] boolValue];
}

base::SingleThreadTaskExecutor CreateMacHostTaskExecutor(bool has_desktop) {
  // ClipboardMac posts to the main thread when the network thread creates it.
  return base::SingleThreadTaskExecutor(
      has_desktop ? base::MessagePumpType::UI : base::MessagePumpType::IO,
      /*is_main_thread=*/true);
}

bool HasScreenPermission() {
  return CGPreflightScreenCaptureAccess();
}
bool HasInputPermission() {
  return AXIsProcessTrusted();
}

void OpenMacHostPermissionSettings(MacHostPermission permission) {
  using Pane = base::mac::SystemSettingsPane;
  if (permission == MacHostPermission::kScreenRecording) {
    if (HasMacDesktop() && !HasScreenPermission())
      CGRequestScreenCaptureAccess();
    base::mac::OpenSystemSettingsPane(Pane::kPrivacySecurity_ScreenRecording);
  } else {
    if (HasMacDesktop() && !HasInputPermission()) {
      NSDictionary* prompt =
          @{(__bridge NSString*)kAXTrustedCheckOptionPrompt : @YES};
      AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)prompt);
    }
    base::mac::OpenSystemSettingsPane(Pane::kPrivacySecurity_Accessibility);
  }
}

namespace {
bool sharing_approved = false;  // Session process, accessed on the UI thread.
}

namespace {
class MacHostWindow {
 public:
  explicit MacHostWindow(scoped_refptr<base::SequencedTaskRunner> network)
      : send_file_(base::BindPostTask(
            std::move(network),
            base::BindRepeating(&HostSessionFiles::SendFromHostWindow))) {}
  ~MacHostWindow() { [panel_ close]; }

  bool Poll() {
    if (StopRequested() || (sharing_approved && !HasMacDesktop()))
      return false;
    if (sharing_approved && !panel_)
      panel_ = [[WRDConversationPanel alloc] initForHostWithSendFile:send_file_];
    const bool can_send = HostSessionFiles::CanSendFromHost();
    [panel_ refreshCanSendFile:can_send];
    // An older Viewer may negotiate file transfer without the chat channel.
    const bool available = panel_ && (Conversation::Get().online() || can_send ||
                                      panel_.hasActiveFile);
    const NSUInteger unread = panel_.unread;
    if (available != available_ || unread != unread_) {
      available_ = available;
      unread_ = unread;
      Status(available ? "CHAT_READY " + std::to_string(unread) : "CHAT_OFF");
    }

    pollfd input{STDIN_FILENO, POLLIN, 0};
    if (poll(&input, 1, 0) <= 0)
      return true;
    char command;
    if (!(input.revents & POLLIN) || read(STDIN_FILENO, &command, 1) != 1)
      return false;
    if (command == kEnableAudioCommand || command == kDisableAudioCommand) {
      SetHostAudioEnabled(command == kEnableAudioCommand);
      return true;
    }
    if (command == kOpenChatCommand && available) {
      if (@available(macOS 14.0, *))
        [NSApp activate];
      else
        [NSApp activateIgnoringOtherApps:YES];
      [panel_ show];
    }
    return true;
  }

 private:
  base::RepeatingClosure send_file_;
  WRDConversationPanel* __strong panel_ = nil;
  bool available_ = false;
  NSUInteger unread_ = 0;
};
}  // namespace

void StartMacHostWindowTimer(base::RepeatingTimer& timer,
                             scoped_refptr<base::SequencedTaskRunner> network,
                             base::RepeatingClosure quit) {
  timer.Start(FROM_HERE, base::Milliseconds(150), base::BindRepeating(
      [](MacHostWindow* window, const base::RepeatingClosure& quit) {
        if (!window->Poll())
          quit.Run();
      }, base::Owned(std::make_unique<MacHostWindow>(std::move(network))),
      std::move(quit)));
}

bool LoadMacHostResources() {
  base::File resources(
      base::apple::MainBundlePath().AppendASCII("Contents/Resources/zh-CN.pak"),
      base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!resources.IsValid())
    return false;
  ui::ResourceBundle::InitSharedInstanceWithPakFileRegion(
      std::move(resources), base::MemoryMappedFile::Region::kWholeFile);
  return true;
}

void InitializeHostPlatform() {
  if (HasMacDesktop()) {
    NSApplication* app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
  }
}

std::unique_ptr<remoting::It2MeHostFactory> CreateHostFactory() {
  return std::make_unique<remoting::It2MeHostFactory>();
}
}  // namespace remote_desktop

using Consent = remoting::It2MeConfirmationDialog;
@interface WRDSharePrompt : NSObject
- (void)showWithCallback:(Consent::ResultCallback)callback;
- (int)reminderChoice;
- (void)dismiss;
@end

@implementation WRDSharePrompt {
  NSAlert* _alert;
  Consent::ResultCallback _callback;
}
- (void)showWithCallback:(Consent::ResultCallback)callback {
  _callback = std::move(callback);
  _alert = WRDSharingPrompt(self, @selector(decline:), @selector(accept:));
  _alert.window.level = NSModalPanelWindowLevel;
  [_alert.window center];
  [_alert.window makeKeyAndOrderFront:nil];
  if (@available(macOS 14.0, *))
    [NSApp activate];
  else
    [NSApp activateIgnoringOtherApps:YES];
}
- (int)reminderChoice {
  return static_cast<int>([(NSPopUpButton*)_alert.accessoryView indexOfSelectedItem]);
}
- (void)accept:(id)sender {
  if (_callback)
    std::move(_callback).Run(Consent::Result::OK);
}
- (void)decline:(id)sender {
  if (_callback)
    std::move(_callback).Run(Consent::Result::CANCEL);
}
- (void)dismiss {
  _callback.Reset();
  [_alert.window orderOut:nil];
  _alert = nil;
}
@end

namespace remoting {
namespace {
class MacShareDialog final : public remote_desktop::ConsentDialog {
 public:
  MacShareDialog(remote_desktop::ReportConsent report, remote_desktop::WaitForConsentReceipt wait) : ConsentDialog(std::move(wait)), report_(std::move(report)) {}
  ~MacShareDialog() override { [prompt_ dismiss]; }

  void Show(const std::string&, ResultCallback callback) override {
    bool desktop = NSApp && remote_desktop::HasMacDesktop();
    if (!desktop || !remote_desktop::HasScreenPermission() ||
        !remote_desktop::HasInputPermission()) {
      Report(desktop ? Status::kPermissionsRequired : Status::kNoDesktop);
      ReturnResult(std::move(callback), Result::CANCEL);
      return;
    }
    callback_ = std::move(callback);
    prompt_ = [[WRDSharePrompt alloc] init];
    [prompt_ showWithCallback:base::BindOnce(&MacShareDialog::Finish,
                                            base::Unretained(this))];
    timer_.Start(FROM_HERE, base::Minutes(1),
                 base::BindOnce(&MacShareDialog::Timeout, base::Unretained(this)));
    Report(Status::kWaiting);
  }

 private:
  using Status = remote_desktop::ConsentStatus;
  void Report(Status status) {
    remote_desktop::Status(remote_desktop::ConsentCode(status));
    report_.Run(status);
  }
  void Timeout() { Complete(Status::kTimeout); }
  void Finish(Result result) {
    if (result != Result::OK)
      Complete(Status::kDeclined);
    else if (!remote_desktop::HasMacDesktop())
      Complete(Status::kNoDesktop);
    else if (!remote_desktop::HasScreenPermission() || !remote_desktop::HasInputPermission())
      Complete(Status::kPermissionsRequired);
    else if (!remote_desktop::prefs::ApproveSharing([prompt_ reminderChoice]))
      Complete(Status::kDialogFailed);
    else
      Complete(Status::kAccepted);
  }
  void Complete(Status status) {
    timer_.Stop();
    [prompt_ dismiss];
    bool approved = status == Status::kAccepted;
    remote_desktop::sharing_approved = approved;
    Report(status);
    ReturnResult(std::move(callback_), approved ? Result::OK : Result::CANCEL);
  }
  remote_desktop::ReportConsent report_;
  WRDSharePrompt* __strong prompt_ = nil;
  ResultCallback callback_;
  base::OneShotTimer timer_;
};
}  // namespace

std::unique_ptr<It2MeConfirmationDialog>
It2MeConfirmationDialogFactory::Create() {
  return remote_desktop::CreateConsentDialog(base::DoNothing(), {});
}
}  // namespace remoting

std::unique_ptr<remoting::It2MeConfirmationDialog> remote_desktop::CreateConsentDialog(
    ReportConsent report, WaitForConsentReceipt wait) {
  return std::make_unique<remoting::MacShareDialog>(std::move(report), std::move(wait));
}
