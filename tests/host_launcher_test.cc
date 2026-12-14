#include "remote_desktop/app/host_launcher.h"

#include <string_view>
#include <utility>

#include "base/check.h"
#include "base/command_line.h"
#include "remote_desktop/app/shell.h"

namespace {

using remote_desktop::HostLauncher;
using remote_desktop::l10n::Id;

void CheckSessionVideoSwitches() {
  using base::CommandLine;
  auto child = [](const CommandLine& source, bool host) {
    CommandLine command(CommandLine::NO_PROGRAM);
    remote_desktop::AppendSessionVideoSwitches(source, host, command);
    return command;
  };
  CommandLine empty(CommandLine::NO_PROGRAM);
  CHECK(child(empty, true).GetSwitches().empty());
  CHECK(child(empty, false).GetSwitches().empty());
  for (const char* mode : {"off", "invalid", "observe", "on"}) {
    CommandLine source(CommandLine::NO_PROGRAM);
    source.AppendSwitchASCII("wrd-adaptive-video", mode);
    source.AppendSwitchASCII("wrd-video-receive-bps", "3100000");
    source.AppendSwitch("unrelated");
    const auto host = child(source, true);
    const bool enabled = std::string_view(mode) == "observe" ||
                         std::string_view(mode) == "on";
    CHECK(host.GetSwitches().size() == (enabled ? 1u : 0u));
    CHECK(host.GetSwitchValueASCII("wrd-adaptive-video") ==
          (enabled ? mode : ""));
    const auto viewer = child(source, false);
    CHECK(viewer.GetSwitches().size() == 1u);
    CHECK(viewer.GetSwitchValueASCII("wrd-video-receive-bps") == "3100000");
  }
  for (const char* flag :
       {"wrd-video-size-table", "wrd-video-refine", "wrd-video-fixed-rate",
        "wrd-video-feedback", "wrd-video-fps", "wrd-video-resolution",
        "wrd-video-quality"}) {
    CommandLine source(CommandLine::NO_PROGRAM);
    source.AppendSwitch(flag);
    CHECK(child(source, true).GetSwitches() == source.GetSwitches());
    CHECK(child(source, false).GetSwitches().empty());
  }
}

void CheckStopAndRenew() {
  HostLauncher host(HostLauncher::Platform::kLinux);
  CHECK(host.button_enabled() && host.button_label() == Id::kNewCode);
  auto first = host.Start().value();
  CHECK(!host.Start());
  CHECK(host.status() == Id::kGettingCode && host.code().empty());
  CHECK(host.button_enabled() && host.button_label() == Id::kStopAssistance);
  CHECK(!host.OnLine(first, "READY 123"));
  CHECK(host.OnLine(first, "READY 012345678901"));
  CHECK(host.code() == "012345678901" && host.status() == Id::kCodeExpires);
  CHECK(host.Stop());
  CHECK(host.status() == Id::kStoppingHost && !host.button_enabled());
  CHECK(host.code().empty() && !host.copy_enabled());
  CHECK(!host.Stop() && !host.Start());
  CHECK(host.should_force_stop(first));
  CHECK(!host.OnLine(first, "READY 333333333333"));
  host.Finished(first, false);
  CHECK(host.code().empty() && host.status() == Id::kHostEnded);
  CHECK(host.button_enabled() && host.button_label() == Id::kNewCode);

  auto next = host.Start().value();
  CHECK(next != first && !host.should_force_stop(first));
  CHECK(!host.OnLine(first, "UNREACHABLE"));
  host.Finished(first, false);
  host.LaunchFailed(first);
  CHECK(host.status() == Id::kGettingCode);
  CHECK(host.OnLine(next, "READY 222222222222"));
  CHECK(host.OnLine(next, "CONNECTING"));
  CHECK(host.code().empty() && host.status() == Id::kLocalRequest);
  CHECK(host.OnLine(next, "CONSENT_ACCEPTED"));
  CHECK(host.status() == Id::kLocalApproved);
  CHECK(host.OnLine(next, "CONNECTED"));
  CHECK(host.status() == Id::kSharing);
  CHECK(host.OnLine(next, "CHAT_READY 2"));
  CHECK(host.unread() && *host.unread() == "2");
  CHECK(host.OnLine(next, "CHAT_OFF") && !host.unread());
  CHECK(host.OnLine(next, "CHAT_READY 0") && host.unread());
  CHECK(host.Stop());
  CHECK(!host.unread() && !host.should_force_stop(first));
  CHECK(host.should_force_stop(next));
  CHECK(!host.OnLine(next, "CHAT_READY 9"));
  CHECK(!host.OnLine(next, "CONSENT_TIMEOUT"));
  host.Finished(next, true);
  CHECK(host.status() == Id::kHostEnded && !host.unread());

  auto third = host.Start().value();
  CHECK(host.OnLine(third, "READY 333333333333"));
  CHECK(host.OnLine(third, "CONSENT_REQUIRED"));
  CHECK(host.code().empty() && host.status() == Id::kLocalRequest);
  CHECK(host.OnLine(third, "CONNECTED"));
  host.Finished(third, true);  // Peer ended the session.
  CHECK(host.button_label() == Id::kNewCode && host.button_enabled());
  CHECK(host.status() == Id::kHostEnded && host.code().empty());
}

void CheckFailures() {
  HostLauncher host(HostLauncher::Platform::kLinux);
  host.LaunchFailed(host.Start().value());
  CHECK(host.status() == Id::kLaunchHostError && host.button_enabled());
  for (const auto& [event, reason] :
       {std::pair{"CONSENT_DECLINED", Id::kDeclined},
        std::pair{"CONSENT_TIMEOUT", Id::kTimedOut},
        std::pair{"DISPLAY_BUSY", Id::kBusy},
        std::pair{"NO_DESKTOP", Id::kLinuxNoDesktop},
        std::pair{"PERMISSIONS_REQUIRED", Id::kPortalPermission},
        std::pair{"CONSENT_ERROR", Id::kPortalError},
        std::pair{"CONFIG_ERROR", Id::kMissingConfig},
        std::pair{"PIN_MISMATCH", Id::kPinMismatch},
        std::pair{"CERT_INVALID", Id::kInvalidCert},
        std::pair{"RATE_LIMIT", Id::kRateLimited},
        std::pair{"ADMISSION_DENIED", Id::kHostAdmissionDenied},
        std::pair{"CAPACITY_FULL", Id::kSignalingFull},
        std::pair{"UNREACHABLE", Id::kUnreachable}}) {
    auto attempt = host.Start().value();
    CHECK(host.OnLine(attempt, event) && host.status() == reason);
    host.OnLine(attempt, "DISCONNECTED");
    CHECK(host.status() == reason);
    host.Finished(attempt, false);
    CHECK(host.status() == reason && host.button_label() == Id::kNewCode);
  }
  host.Finished(host.Start().value(), false);
  CHECK(host.status() == Id::kHostExited);
}

void CheckWindows() {
  HostLauncher host(HostLauncher::Platform::kWindows);
  auto attempt = host.Start().value();
  CHECK(host.OnLine(attempt, "READY 012345678901") && host.copy_enabled());
  CHECK(host.status() == Id::kCodeExpires);
  CHECK(host.Stop(HostLauncher::AfterStop::kRenew) && host.code().empty());
  CHECK(host.Finished(attempt, false));  // Manual renewal or code expiry.
  attempt = host.Start().value();
  CHECK(host.Stop(HostLauncher::AfterStop::kSessionError));
  CHECK(!host.Finished(attempt, true) && host.status() == Id::kHostExited);
  for (bool success : {true, false}) {
    attempt = host.Start().value();
    CHECK(host.OnLine(attempt, "CONNECTING") && host.requested());
    CHECK(host.OnLine(attempt, "CONSENT_REQUIRED"));
    CHECK(host.OnLine(attempt, "CONNECTED") && host.connected());
    CHECK(host.OnLine(attempt, "DISCONNECTED") && !host.connected());
    CHECK(host.Finished(attempt, success) == success);
    CHECK(!host.Finished(attempt, true));
  }
}

void CheckMac() {
  HostLauncher host(HostLauncher::Platform::kMac);
  host.SetIdleStatus(Id::kMacUnlock);
  CHECK(host.button_label() == Id::kGenerateCode && host.status() == Id::kMacUnlock);
  auto attempt = host.Start().value();
  host.LaunchFailed(attempt, Id::kEmpty);
  CHECK(host.button_label() == Id::kGenerateCode && host.status() == Id::kEmpty);
  attempt = host.Start().value();
  CHECK(host.OnLine(attempt, "READY 012345678901") && host.copy_enabled());
  CHECK(host.Stop() && !host.copy_enabled() && host.status() == Id::kStoppingHost);
  CHECK(!host.Finished(attempt, false) && host.status() == Id::kHostEnded);
  CHECK(host.button_label() == Id::kNewCode);
  attempt = host.Start().value();
  CHECK(host.OnLine(attempt, "CONSENT_DECLINED"));
  CHECK(host.OnLine(attempt, "HOST_ERROR") && host.status() == Id::kDeclined);
  CHECK(!host.Finished(attempt, false) && host.status() == Id::kDeclined);
  attempt = host.Start().value();
  CHECK(host.OnLine(attempt, "CONNECTED") && host.status() == Id::kSharing);
  CHECK(!host.Finished(attempt, true) && host.status() == Id::kHostEnded);
}

void CheckExpiryAndErrors(HostLauncher::Platform platform) {
  HostLauncher host(platform);
  auto attempt = host.Start().value();
  CHECK(!host.awaiting_claim(attempt));
  CHECK(host.OnLine(attempt, "READY 012345678901") && host.awaiting_claim(attempt));
  CHECK(!host.OnLine(attempt, "READY 012345678901"));
  CHECK(host.Stop(HostLauncher::AfterStop::kExpired) && !host.awaiting_claim(attempt));
  CHECK(host.code().empty() && host.status() == Id::kHostCodeExpired);
  CHECK(host.Finished(attempt, true) == (platform == HostLauncher::Platform::kWindows));
  CHECK(host.status() == Id::kHostCodeExpired);
  const auto next = host.Start().value();
  CHECK(!host.awaiting_claim(attempt));
  CHECK(host.OnLine(next, "READY 222222222222") && host.awaiting_claim(next));
  CHECK(host.OnLine(next, "CONSENT_ACCEPTED") && !host.awaiting_claim(next));
  CHECK(!host.OnLine(next, "READY 222222222222"));
  CHECK(host.OnLine(next, "CONNECTED") && host.OnLine(next, "CHAT_READY 2"));
  CHECK(host.ChatLabel() == std::string(remote_desktop::l10n::Tr(Id::kChat)) + " (2)");
  CHECK(host.OnLine(next, "DISCONNECTED") && !host.unread());
  CHECK(host.ChatLabel() == remote_desktop::l10n::Tr(Id::kChat));
  host.Finished(next, true);
  for (const auto& [event, reason] :
       {std::pair{"CONFIG_ERROR", Id::kMissingConfig}, {"RATE_LIMIT", Id::kRateLimited},
        {"CERT_INVALID", Id::kInvalidCert}, {"PIN_MISMATCH", Id::kPinMismatch},
        {"INVALID", Id::kHostInvalidCode}, {"CODE_UNAVAILABLE", Id::kHostInvalidCode},
        {"UNREACHABLE", Id::kUnreachable}, {"HOST_ERROR", Id::kGetNewCode}}) {
    auto child = host.Start().value();
    CHECK(host.OnLine(child, event) && host.status() == reason);
    CHECK(host.OnLine(child, "HOST_ERROR") && host.status() == reason);
    CHECK(host.OnLine(child, "UNREACHABLE") && host.status() == reason);
    CHECK(!host.OnLine(child, "CONNECTED"));
    host.Finished(child, false);
    CHECK(host.status() == reason);
  }
}

}  // namespace

int main() {
  CheckSessionVideoSwitches();
  CheckStopAndRenew();
  CheckFailures();
  CheckWindows();
  CheckMac();
  for (auto platform : {HostLauncher::Platform::kLinux, HostLauncher::Platform::kMac,
                        HostLauncher::Platform::kWindows})
    CheckExpiryAndErrors(platform);
}
