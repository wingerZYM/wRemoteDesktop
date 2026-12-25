#include "remote_desktop/app/host_launcher.h"

#include <string_view>
#include <utility>

#include "base/command_line.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/shared/diagnostics.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {

using remote_desktop::HostLauncher;
using remote_desktop::l10n::Id;

TEST(HostLauncherTest, SessionVideoSwitches) {
  using base::CommandLine;
  auto child = [](const CommandLine& source, bool host) {
    CommandLine command(CommandLine::NO_PROGRAM);
    remote_desktop::AppendSessionVideoSwitches(source, host, command);
    return command;
  };
  CommandLine empty(CommandLine::NO_PROGRAM);
  ASSERT_TRUE(child(empty, true).GetSwitches().empty());
  ASSERT_TRUE(child(empty, false).GetSwitches().empty());
  for (const char* mode : {"off", "invalid", "observe", "on"}) {
    CommandLine source(CommandLine::NO_PROGRAM);
    source.AppendSwitchASCII("wrd-adaptive-video", mode);
    source.AppendSwitchASCII("wrd-video-receive-bps", "3100000");
    source.AppendSwitch("unrelated");
    const auto host = child(source, true);
    const bool valid = std::string_view(mode) != "invalid";
    ASSERT_TRUE(host.GetSwitches().size() == (valid ? 1u : 0u));
    ASSERT_TRUE(host.GetSwitchValueASCII("wrd-adaptive-video") ==
                (valid ? mode : ""));
    const auto viewer = child(source, false);
    ASSERT_TRUE(viewer.GetSwitches().size() == 1u);
    ASSERT_TRUE(viewer.GetSwitchValueASCII("wrd-video-receive-bps") ==
                "3100000");
  }
  for (const char* flag :
       {"wrd-video-size-table", "wrd-video-refine", "wrd-video-fixed-rate",
        "wrd-video-feedback", "wrd-video-fps", "wrd-video-resolution",
        "wrd-video-quality"}) {
    CommandLine source(CommandLine::NO_PROGRAM);
    source.AppendSwitch(flag);
    ASSERT_TRUE(child(source, true).GetSwitches() == source.GetSwitches());
    ASSERT_TRUE(child(source, false).GetSwitches().empty());
  }
}

TEST(HostLauncherTest, LostReceiptSurvivesExitUntilNewSession) {
  HostLauncher host(HostLauncher::Platform::kWindows);
  const auto first = host.Start().value();
  host.OnLine(first, "CONNECTED");
  host.OnLine(first, "UPLOAD_WAITING_RECEIPT");
  host.OnLine(first, "UPLOAD_UNCONFIRMED");
  host.OnLine(first, "UPLOAD_SENT");
  EXPECT_FALSE(host.Finished(first, true));
  EXPECT_EQ(host.status(), Id::kSaveUnconfirmed);
  const auto next = host.Start().value();
  EXPECT_EQ(host.status(), Id::kGettingCode);
  host.OnLine(first, "UPLOAD_UNCONFIRMED");
  host.OnLine(next, "CONNECTED");
  host.OnLine(next, "UPLOAD_WAITING_RECEIPT");
  host.OnLine(next, "UPLOAD_SENT");
  EXPECT_TRUE(host.Finished(next, true));
  EXPECT_NE(host.status(), Id::kSaveUnconfirmed);
}

TEST(HostLauncherTest, FinalPerformanceSampleBelongsOnlyToStoppingAttempt) {
  namespace ds = remote_desktop::diagnostics;
  constexpr char sample[] =
      R"(PERF_SAMPLE {"schema":1,"host":true,"interval_ms":150,)"
      R"("elapsed_ms":1150,"encoded":3,"encoder_fallback":"timeout"})";
  HostLauncher host(HostLauncher::Platform::kWindows);
  const auto first = host.Start().value();
  ASSERT_TRUE(host.Stop());
  EXPECT_FALSE(host.OnLine(first, sample));
  EXPECT_FALSE(host.OnLine(first, "READY 111111111111"));
  EXPECT_TRUE(host.code().empty());
  host.Finished(first, true);
  ASSERT_EQ(ds::Read().performance_samples.size(), 1u);
  EXPECT_TRUE(ds::Read().ended);
  const auto next = host.Start().value();
  EXPECT_FALSE(host.OnLine(first, sample));
  EXPECT_TRUE(ds::Read().performance_samples.empty());
  host.Finished(next, false);
}

TEST(HostLauncherTest, StopAndRenew) {
  HostLauncher host(HostLauncher::Platform::kLinux);
  ASSERT_TRUE(host.button_enabled() && host.button_label() == Id::kNewCode);
  auto first = host.Start().value();
  ASSERT_TRUE(!host.Start());
  ASSERT_TRUE(host.status() == Id::kGettingCode && host.code().empty());
  ASSERT_TRUE(host.button_enabled() &&
              host.button_label() == Id::kStopAssistance);
  ASSERT_TRUE(!host.OnLine(first, "READY 123"));
  ASSERT_TRUE(host.OnLine(first, "READY 012345678901"));
  ASSERT_TRUE(host.code() == "012345678901" &&
              host.status() == Id::kCodeExpires);
  ASSERT_TRUE(host.Stop());
  ASSERT_TRUE(host.status() == Id::kStoppingHost && !host.button_enabled());
  ASSERT_TRUE(host.code().empty() && !host.copy_enabled());
  ASSERT_TRUE(!host.Stop() && !host.Start());
  ASSERT_TRUE(host.should_force_stop(first));
  ASSERT_TRUE(!host.OnLine(first, "READY 333333333333"));
  host.Finished(first, false);
  ASSERT_TRUE(host.code().empty() && host.status() == Id::kHostEnded);
  ASSERT_TRUE(host.button_enabled() && host.button_label() == Id::kNewCode);

  auto next = host.Start().value();
  ASSERT_TRUE(next != first && !host.should_force_stop(first));
  ASSERT_TRUE(!host.OnLine(first, "UNREACHABLE"));
  host.Finished(first, false);
  host.LaunchFailed(first);
  ASSERT_TRUE(host.status() == Id::kGettingCode);
  ASSERT_TRUE(host.OnLine(next, "READY 222222222222"));
  ASSERT_TRUE(host.OnLine(next, "CONNECTING"));
  ASSERT_TRUE(host.code().empty() && host.status() == Id::kLocalRequest);
  ASSERT_TRUE(host.OnLine(next, "CONSENT_ACCEPTED"));
  ASSERT_TRUE(host.status() == Id::kLocalApproved);
  ASSERT_TRUE(host.OnLine(next, "CONNECTED"));
  ASSERT_TRUE(host.status() == Id::kSharing);
  ASSERT_TRUE(host.OnLine(next, "CHAT_READY 2"));
  ASSERT_TRUE(host.unread() && *host.unread() == "2");
  ASSERT_TRUE(host.OnLine(next, "CHAT_OFF") && !host.unread());
  ASSERT_TRUE(host.OnLine(next, "CHAT_READY 0") && host.unread());
  ASSERT_TRUE(host.Stop());
  ASSERT_TRUE(!host.unread() && !host.should_force_stop(first));
  ASSERT_TRUE(host.should_force_stop(next));
  ASSERT_TRUE(!host.OnLine(next, "CHAT_READY 9"));
  ASSERT_TRUE(!host.OnLine(next, "CONSENT_TIMEOUT"));
  host.Finished(next, true);
  ASSERT_TRUE(host.status() == Id::kHostEnded && !host.unread());

  auto third = host.Start().value();
  ASSERT_TRUE(host.OnLine(third, "READY 333333333333"));
  ASSERT_TRUE(host.OnLine(third, "CONSENT_REQUIRED"));
  ASSERT_TRUE(host.code().empty() && host.status() == Id::kLocalRequest);
  ASSERT_TRUE(host.OnLine(third, "CONNECTED"));
  host.Finished(third, true);  // Peer ended the session.
  ASSERT_TRUE(host.button_label() == Id::kNewCode && host.button_enabled());
  ASSERT_TRUE(host.status() == Id::kHostEnded && host.code().empty());
}

TEST(HostLauncherTest, Failures) {
  HostLauncher host(HostLauncher::Platform::kLinux);
  host.LaunchFailed(host.Start().value());
  ASSERT_TRUE(host.status() == Id::kLaunchHostError && host.button_enabled());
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
    ASSERT_TRUE(host.OnLine(attempt, event) && host.status() == reason);
    host.OnLine(attempt, "DISCONNECTED");
    ASSERT_TRUE(host.status() == reason);
    host.Finished(attempt, false);
    ASSERT_TRUE(host.status() == reason && host.button_label() == Id::kNewCode);
  }
  host.Finished(host.Start().value(), false);
  ASSERT_TRUE(host.status() == Id::kHostExited);
}

TEST(HostLauncherTest, Windows) {
  HostLauncher host(HostLauncher::Platform::kWindows);
  auto attempt = host.Start().value();
  ASSERT_TRUE(host.OnLine(attempt, "READY 012345678901") &&
              host.copy_enabled());
  ASSERT_TRUE(host.status() == Id::kCodeExpires);
  ASSERT_TRUE(host.Stop(HostLauncher::AfterStop::kRenew) &&
              host.code().empty());
  ASSERT_TRUE(host.Finished(attempt, false));  // Manual renewal or code expiry.
  attempt = host.Start().value();
  ASSERT_TRUE(host.Stop(HostLauncher::AfterStop::kSessionError));
  ASSERT_TRUE(!host.Finished(attempt, true) &&
              host.status() == Id::kHostExited);
  for (bool success : {true, false}) {
    attempt = host.Start().value();
    ASSERT_TRUE(host.OnLine(attempt, "CONNECTING") && host.requested());
    ASSERT_TRUE(host.OnLine(attempt, "CONSENT_REQUIRED"));
    ASSERT_TRUE(host.OnLine(attempt, "CONNECTED") && host.connected());
    ASSERT_TRUE(host.OnLine(attempt, "DISCONNECTED") && !host.connected());
    ASSERT_TRUE(host.Finished(attempt, success) == success);
    ASSERT_TRUE(!host.Finished(attempt, true));
  }
}

TEST(HostLauncherTest, Mac) {
  HostLauncher host(HostLauncher::Platform::kMac);
  host.SetIdleStatus(Id::kMacUnlock);
  ASSERT_TRUE(host.button_label() == Id::kGenerateCode &&
              host.status() == Id::kMacUnlock);
  auto attempt = host.Start().value();
  host.LaunchFailed(attempt, Id::kEmpty);
  ASSERT_TRUE(host.button_label() == Id::kGenerateCode &&
              host.status() == Id::kEmpty);
  attempt = host.Start().value();
  ASSERT_TRUE(host.OnLine(attempt, "READY 012345678901") &&
              host.copy_enabled());
  ASSERT_TRUE(host.Stop() && !host.copy_enabled() &&
              host.status() == Id::kStoppingHost);
  ASSERT_TRUE(!host.Finished(attempt, false) &&
              host.status() == Id::kHostEnded);
  ASSERT_TRUE(host.button_label() == Id::kNewCode);
  attempt = host.Start().value();
  ASSERT_TRUE(host.OnLine(attempt, "CONSENT_DECLINED"));
  ASSERT_TRUE(host.OnLine(attempt, "HOST_ERROR") &&
              host.status() == Id::kDeclined);
  ASSERT_TRUE(!host.Finished(attempt, false) && host.status() == Id::kDeclined);
  attempt = host.Start().value();
  ASSERT_TRUE(host.OnLine(attempt, "CONNECTED") &&
              host.status() == Id::kSharing);
  ASSERT_TRUE(!host.Finished(attempt, true) && host.status() == Id::kHostEnded);
}

void CheckExpiryAndErrors(HostLauncher::Platform platform) {
  HostLauncher host(platform);
  auto attempt = host.Start().value();
  ASSERT_TRUE(!host.awaiting_claim(attempt));
  ASSERT_TRUE(host.OnLine(attempt, "READY 012345678901") &&
              host.awaiting_claim(attempt));
  ASSERT_TRUE(!host.OnLine(attempt, "READY 012345678901"));
  ASSERT_TRUE(host.Stop(HostLauncher::AfterStop::kExpired) &&
              !host.awaiting_claim(attempt));
  ASSERT_TRUE(host.code().empty() && host.status() == Id::kHostCodeExpired);
  ASSERT_TRUE(host.Finished(attempt, true) ==
              (platform == HostLauncher::Platform::kWindows));
  ASSERT_TRUE(host.status() == Id::kHostCodeExpired);
  const auto next = host.Start().value();
  ASSERT_TRUE(!host.awaiting_claim(attempt));
  ASSERT_TRUE(host.OnLine(next, "READY 222222222222") &&
              host.awaiting_claim(next));
  ASSERT_TRUE(host.OnLine(next, "CONSENT_ACCEPTED") &&
              !host.awaiting_claim(next));
  ASSERT_TRUE(!host.OnLine(next, "READY 222222222222"));
  ASSERT_TRUE(host.OnLine(next, "CONNECTED") &&
              host.OnLine(next, "CHAT_READY 2"));
  ASSERT_TRUE(host.ChatLabel() ==
              std::string(remote_desktop::l10n::Tr(Id::kChat)) + " (2)");
  ASSERT_TRUE(host.OnLine(next, "DISCONNECTED") && !host.unread());
  ASSERT_TRUE(host.ChatLabel() == remote_desktop::l10n::Tr(Id::kChat));
  host.Finished(next, true);
  for (const auto& [event, reason] :
       {std::pair{"CONFIG_ERROR", Id::kMissingConfig},
        {"RATE_LIMIT", Id::kRateLimited},
        {"CERT_INVALID", Id::kInvalidCert},
        {"PIN_MISMATCH", Id::kPinMismatch},
        {"INVALID", Id::kHostInvalidCode},
        {"CODE_UNAVAILABLE", Id::kHostInvalidCode},
        {"UNREACHABLE", Id::kUnreachable},
        {"HOST_ERROR", Id::kGetNewCode}}) {
    auto child = host.Start().value();
    ASSERT_TRUE(host.OnLine(child, event) && host.status() == reason);
    ASSERT_TRUE(host.OnLine(child, "HOST_ERROR") && host.status() == reason);
    ASSERT_TRUE(host.OnLine(child, "UNREACHABLE") && host.status() == reason);
    ASSERT_TRUE(!host.OnLine(child, "CONNECTED"));
    host.Finished(child, false);
    ASSERT_TRUE(host.status() == reason);
  }
}

}  // namespace

TEST(HostLauncherTest, LinuxExpiryAndErrors) {
  CheckExpiryAndErrors(HostLauncher::Platform::kLinux);
}
TEST(HostLauncherTest, MacExpiryAndErrors) {
  CheckExpiryAndErrors(HostLauncher::Platform::kMac);
}
TEST(HostLauncherTest, WindowsExpiryAndErrors) {
  CheckExpiryAndErrors(HostLauncher::Platform::kWindows);
}
