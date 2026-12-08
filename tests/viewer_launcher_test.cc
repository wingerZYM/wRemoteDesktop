#include "remote_desktop/app/viewer_launcher.h"

#include <utility>

#include "base/check.h"

namespace {

using remote_desktop::ViewerLauncher;
using remote_desktop::l10n::Id;

void CheckActionsAndReconnect() {
  ViewerLauncher launcher;
  CHECK(launcher.input_enabled());
  CHECK(!launcher.button_enabled());
  CHECK(launcher.button_label() == Id::kConnect);
  launcher.InputChanged("bad code");
  CHECK(launcher.message().id == Id::kInvalidTwelveDigits);
  CHECK(!launcher.Start());

  launcher.InputChanged("111111111111");
  CHECK(launcher.message().id == Id::kReadyToConnect);
  auto first = launcher.Start().value();
  CHECK(!launcher.Start());
  CHECK(!launcher.input_enabled());
  CHECK(launcher.button_label() == Id::kCancelConnection);
  CHECK(launcher.OnLine(first, "REQUESTING"));
  CHECK(!launcher.awaiting_startup(first));
  CHECK(launcher.OnLine(first, "CONSENT_REQUIRED"));
  CHECK(launcher.message().id == Id::kAwaitingConsent);
  CHECK(launcher.Stop());
  CHECK(!launcher.Stop());
  CHECK(!launcher.button_enabled());
  CHECK(launcher.should_force_stop(first));
  CHECK(!launcher.OnLine(first, "CONNECTED"));
  CHECK(!launcher.OnLine(first, "UNREACHABLE"));
  launcher.Finished(first, false);
  CHECK(launcher.message().id == Id::kCanceled);
  CHECK(launcher.input_enabled() && launcher.button_enabled());

  launcher.InputChanged("222222222222");
  auto second = launcher.Start().value();
  CHECK(first != second);
  CHECK(!launcher.should_force_stop(first));
  CHECK(!launcher.OnLine(first, "FIRST_FRAME 1x1"));
  launcher.Finished(first, true);
  CHECK(launcher.message().id == Id::kVerifying);
  CHECK(launcher.OnLine(second, "CONNECTED"));
  CHECK(launcher.button_label() == Id::kDisconnect);
  CHECK(launcher.message().id == Id::kAwaitingFrame);
  CHECK(!launcher.OnLine(second, "REQUESTING"));
  CHECK(launcher.OnLine(second, "FIRST_FRAME 640x480"));
  CHECK(launcher.message().id == Id::kFirstFrame);
  CHECK(launcher.message().argument == "640x480");
  CHECK(launcher.Stop());
  CHECK(!launcher.should_force_stop(first));
  CHECK(launcher.should_force_stop(second));
  launcher.Finished(second, true);
  CHECK(launcher.message().id == Id::kDisconnected && !launcher.button_enabled());
  CHECK(launcher.button_label() == Id::kConnect);

  launcher.InputChanged("333333333333");
  auto third = launcher.Start().value();
  CHECK(launcher.OnLine(third, "FIRST_FRAME 1280x720"));
  CHECK(launcher.message().argument == "1280x720");
  launcher.Finished(third, true);
  CHECK(launcher.message().id == Id::kSessionEnded && !launcher.Start());
}

void CheckFailureReasons() {
  ViewerLauncher launcher;
  launcher.InputChanged("123456789012");
  auto attempt = launcher.Start().value();
  launcher.LaunchFailed(attempt);
  CHECK(launcher.input_enabled() && launcher.button_enabled());
  CHECK(launcher.message().id == Id::kLaunchViewerError);

  for (const auto& [event, reason] :
       {std::pair{"CONSENT_DECLINED", Id::kRemoteDeclined},
        std::pair{"NO_DESKTOP", Id::kNoRemoteDesktop},
        std::pair{"CONSENT_TIMEOUT", Id::kRemoteTimeout},
        std::pair{"UNREACHABLE", Id::kUnreachable}}) {
    attempt = launcher.Start().value();
    CHECK(launcher.OnLine(attempt, "CONSENT_REQUIRED"));
    CHECK(launcher.OnLine(attempt, event));
    CHECK(!launcher.OnLine(attempt, "CONNECTED"));
    CHECK(!launcher.OnLine(attempt, "UNREACHABLE"));
    launcher.Finished(attempt, false);
    CHECK(launcher.message().id == reason);
  }
  attempt = launcher.Start().value();
  CHECK(launcher.OnLine(attempt, "CONNECTED"));
  launcher.Finished(attempt, false);
  CHECK(launcher.message().id == Id::kLostBeforeFrame);
}

void CheckStartupAndValidation() {
  ViewerLauncher launcher;
  CHECK(launcher.message().id == Id::kEnterHostCode && !launcher.button_enabled());
  launcher.InputChanged("short");
  CHECK(launcher.message().id == Id::kInvalidTwelveDigits && !launcher.button_enabled());
  CHECK(!launcher.Start());
  launcher.InputChanged("123456789012");
  CHECK(launcher.message().id == Id::kReadyToConnect && launcher.button_enabled());
  auto attempt = launcher.Start().value();
  CHECK(launcher.awaiting_startup(attempt));
  CHECK(!launcher.OnLine(attempt, "unknown") && launcher.awaiting_startup(attempt));
  CHECK(launcher.Stop(ViewerLauncher::StopReason::kSessionError));
  CHECK(!launcher.awaiting_startup(attempt));
  CHECK(!launcher.user_stopping());
  launcher.Finished(attempt, true);
  CHECK(launcher.message().id == Id::kConnectFailed);

  attempt = launcher.Start().value();
  CHECK(launcher.OnLine(attempt, "CONSENT_DECLINED"));
  CHECK(!launcher.button_enabled() && !launcher.awaiting_startup(attempt));
  CHECK(launcher.Stop() && launcher.message().id == Id::kRemoteDeclined);
  launcher.Finished(attempt, false);
  CHECK(launcher.message().id == Id::kRemoteDeclined);
}

}  // namespace

int main() {
  ViewerLauncher launcher;
  launcher.InputChanged("1234 5678 9012");
  auto attempt = launcher.Start().value();
  CHECK(launcher.OnLine(attempt, "CONNECTED"));
  CHECK(launcher.OnLine(attempt, "FIRST_FRAME 1280x720"));
  CHECK(launcher.OnLine(attempt, "LOCAL_DISCONNECT"));
  launcher.Finished(attempt, true);
  CHECK(launcher.message().id == Id::kDisconnected);
  launcher.InputChanged("1234 5678 90ab");
  CHECK(!launcher.button_enabled());
  CheckActionsAndReconnect();
  CheckFailureReasons();
  CheckStartupAndValidation();
  return 0;
}
