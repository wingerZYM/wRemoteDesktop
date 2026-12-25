#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/shared/diagnostics.h"

#include <utility>

#include "testing/gtest/include/gtest/gtest.h"

namespace {

using remote_desktop::ViewerLauncher;
using remote_desktop::l10n::Id;

TEST(ViewerLauncherTest, ExitWhileAwaitingReceiptAndLateReply) {
  ViewerLauncher viewer;
  viewer.InputChanged("111111111111");
  const auto first = viewer.Start().value();
  viewer.OnLine(first, "UPLOAD_WAITING_RECEIPT");
  viewer.Finished(first, false);
  viewer.InputChanged("222222222222");
  EXPECT_EQ(viewer.message().id, Id::kSaveUnconfirmed);
  const auto next = viewer.Start().value();
  EXPECT_EQ(viewer.message().id, Id::kVerifying);
  viewer.OnLine(next, "UPLOAD_WAITING_RECEIPT");
  viewer.Stop();
  viewer.OnLine(next, "UPLOAD_CANCELED");
  viewer.Finished(next, true);
  EXPECT_NE(viewer.message().id, Id::kSaveUnconfirmed);
  viewer.InputChanged("333333333333");
  const auto third = viewer.Start().value();
  viewer.OnLine(third, "UPLOAD_UNCONFIRMED");
  viewer.Finished(third, true);
  viewer.ResetForHosting();
  EXPECT_EQ(viewer.message().id, Id::kEnterHostCode);
  EXPECT_FALSE(viewer.button_enabled());
}

TEST(ViewerLauncherTest, KeepsShortHistoryUntilTheNextConnection) {
  namespace ds = remote_desktop::diagnostics;
  constexpr char sample[] =
      R"(PERF_SAMPLE {"schema":1,"host":false,"interval_ms":250,)"
      R"("elapsed_ms":1250,"received":3,"key_sent":1,"key_max_ms":125})";
  ViewerLauncher viewer;
  viewer.InputChanged("111111111111");
  const auto first = viewer.Start().value();
  ASSERT_TRUE(viewer.Stop());
  EXPECT_FALSE(viewer.OnLine(first, sample));
  viewer.Finished(first, true);
  EXPECT_EQ(ds::Read().performance_samples.size(), 1u);
  viewer.InputChanged("222222222222");
  const auto next = viewer.Start().value();
  EXPECT_FALSE(viewer.OnLine(first, sample));
  EXPECT_TRUE(ds::Read().performance_samples.empty());
  viewer.Finished(next, false);
}

TEST(ViewerLauncherTest, ActionsAndReconnect) {
  ViewerLauncher launcher;
  ASSERT_TRUE(launcher.input_enabled());
  ASSERT_TRUE(!launcher.button_enabled());
  ASSERT_TRUE(launcher.button_label() == Id::kConnect);
  launcher.InputChanged("bad code");
  ASSERT_TRUE(launcher.message().id == Id::kInvalidTwelveDigits);
  ASSERT_TRUE(!launcher.Start());

  launcher.InputChanged("111111111111");
  ASSERT_TRUE(launcher.message().id == Id::kReadyToConnect);
  auto first = launcher.Start().value();
  ASSERT_TRUE(!launcher.Start());
  ASSERT_TRUE(!launcher.input_enabled());
  ASSERT_TRUE(launcher.button_label() == Id::kCancelConnection);
  ASSERT_TRUE(launcher.OnLine(first, "REQUESTING"));
  ASSERT_TRUE(!launcher.awaiting_startup(first));
  ASSERT_TRUE(launcher.OnLine(first, "CONSENT_REQUIRED"));
  ASSERT_TRUE(launcher.message().id == Id::kAwaitingConsent);
  ASSERT_TRUE(launcher.Stop());
  ASSERT_TRUE(!launcher.Stop());
  ASSERT_TRUE(!launcher.button_enabled());
  ASSERT_TRUE(launcher.should_force_stop(first));
  ASSERT_TRUE(!launcher.OnLine(first, "CONNECTED"));
  ASSERT_TRUE(!launcher.OnLine(first, "UNREACHABLE"));
  launcher.Finished(first, false);
  ASSERT_TRUE(launcher.message().id == Id::kCanceled);
  ASSERT_TRUE(launcher.input_enabled() && launcher.button_enabled());

  launcher.InputChanged("222222222222");
  auto second = launcher.Start().value();
  ASSERT_TRUE(first != second);
  ASSERT_TRUE(!launcher.should_force_stop(first));
  ASSERT_TRUE(!launcher.OnLine(first, "FIRST_FRAME 1x1"));
  launcher.Finished(first, true);
  ASSERT_TRUE(launcher.message().id == Id::kVerifying);
  ASSERT_TRUE(launcher.OnLine(second, "CONNECTED"));
  ASSERT_TRUE(launcher.button_label() == Id::kDisconnect);
  ASSERT_TRUE(launcher.message().id == Id::kAwaitingFrame);
  ASSERT_TRUE(!launcher.OnLine(second, "REQUESTING"));
  ASSERT_TRUE(launcher.OnLine(second, "FIRST_FRAME 640x480"));
  ASSERT_TRUE(launcher.message().id == Id::kFirstFrame);
  ASSERT_TRUE(launcher.message().argument == "640x480");
  ASSERT_TRUE(launcher.Stop());
  ASSERT_TRUE(!launcher.should_force_stop(first));
  ASSERT_TRUE(launcher.should_force_stop(second));
  launcher.Finished(second, true);
  ASSERT_TRUE(launcher.message().id == Id::kDisconnected &&
              !launcher.button_enabled());
  ASSERT_TRUE(launcher.button_label() == Id::kConnect);

  launcher.InputChanged("333333333333");
  auto third = launcher.Start().value();
  ASSERT_TRUE(launcher.OnLine(third, "FIRST_FRAME 1280x720"));
  ASSERT_TRUE(launcher.message().argument == "1280x720");
  launcher.Finished(third, true);
  ASSERT_TRUE(launcher.message().id == Id::kSessionEnded && !launcher.Start());
}

TEST(ViewerLauncherTest, FailureReasons) {
  ViewerLauncher launcher;
  launcher.InputChanged("123456789012");
  auto attempt = launcher.Start().value();
  launcher.LaunchFailed(attempt);
  ASSERT_TRUE(launcher.input_enabled() && launcher.button_enabled());
  ASSERT_TRUE(launcher.message().id == Id::kLaunchViewerError);

  for (const auto& [event, reason] :
       {std::pair{"CONSENT_DECLINED", Id::kRemoteDeclined},
        std::pair{"NO_DESKTOP", Id::kNoRemoteDesktop},
        std::pair{"CONSENT_TIMEOUT", Id::kRemoteTimeout},
        std::pair{"UNREACHABLE", Id::kUnreachable}}) {
    attempt = launcher.Start().value();
    ASSERT_TRUE(launcher.OnLine(attempt, "CONSENT_REQUIRED"));
    ASSERT_TRUE(launcher.OnLine(attempt, event));
    ASSERT_TRUE(!launcher.OnLine(attempt, "CONNECTED"));
    ASSERT_TRUE(!launcher.OnLine(attempt, "UNREACHABLE"));
    launcher.Finished(attempt, false);
    ASSERT_TRUE(launcher.message().id == reason);
  }
  attempt = launcher.Start().value();
  ASSERT_TRUE(launcher.OnLine(attempt, "CONNECTED"));
  ASSERT_TRUE(!launcher.OnLine(attempt, "CONNECTION_FAILED"));
  launcher.Finished(attempt, false);
  ASSERT_TRUE(launcher.message().id == Id::kLostBeforeFrame);

  // A channel can close before the Host's shutdown notification reaches
  // the Viewer. Preserve the established session's end message.
  for (bool success : {false, true}) {
    launcher.InputChanged("123456789012");
    attempt = launcher.Start().value();
    ASSERT_TRUE(launcher.OnLine(attempt, "CONNECTED"));
    ASSERT_TRUE(launcher.OnLine(attempt, "FIRST_FRAME 1920x1080"));
    ASSERT_TRUE(!launcher.OnLine(attempt, "CONNECTION_FAILED"));
    launcher.Finished(attempt, success);
    ASSERT_TRUE(launcher.message().id == Id::kSessionEnded);
  }
}

TEST(ViewerLauncherTest, StartupAndValidation) {
  ViewerLauncher launcher;
  ASSERT_TRUE(launcher.message().id == Id::kEnterHostCode &&
              !launcher.button_enabled());
  launcher.InputChanged("short");
  ASSERT_TRUE(launcher.message().id == Id::kInvalidTwelveDigits &&
              !launcher.button_enabled());
  ASSERT_TRUE(!launcher.Start());
  launcher.InputChanged("123456789012");
  ASSERT_TRUE(launcher.message().id == Id::kReadyToConnect &&
              launcher.button_enabled());
  auto attempt = launcher.Start().value();
  ASSERT_TRUE(launcher.awaiting_startup(attempt));
  ASSERT_TRUE(!launcher.OnLine(attempt, "unknown") &&
              launcher.awaiting_startup(attempt));
  ASSERT_TRUE(launcher.Stop(ViewerLauncher::StopReason::kSessionError));
  ASSERT_TRUE(!launcher.awaiting_startup(attempt));
  ASSERT_TRUE(!launcher.user_stopping());
  launcher.Finished(attempt, true);
  ASSERT_TRUE(launcher.message().id == Id::kConnectFailed);

  attempt = launcher.Start().value();
  ASSERT_TRUE(launcher.OnLine(attempt, "CONSENT_DECLINED"));
  ASSERT_TRUE(!launcher.button_enabled() &&
              !launcher.awaiting_startup(attempt));
  ASSERT_TRUE(launcher.Stop() && launcher.message().id == Id::kRemoteDeclined);
  launcher.Finished(attempt, false);
  ASSERT_TRUE(launcher.message().id == Id::kRemoteDeclined);
}

}  // namespace

TEST(ViewerLauncherTest, DisconnectAndInvalidInput) {
  ViewerLauncher launcher;
  launcher.InputChanged("1234 5678 9012");
  auto attempt = launcher.Start().value();
  ASSERT_TRUE(launcher.OnLine(attempt, "CONNECTED"));
  ASSERT_TRUE(launcher.OnLine(attempt, "FIRST_FRAME 1280x720"));
  ASSERT_TRUE(launcher.OnLine(attempt, "LOCAL_DISCONNECT"));
  launcher.Finished(attempt, true);
  ASSERT_TRUE(launcher.message().id == Id::kDisconnected);
  launcher.InputChanged("1234 5678 90ab");
  ASSERT_TRUE(!launcher.button_enabled());
}
