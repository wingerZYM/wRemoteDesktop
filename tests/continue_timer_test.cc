#include <array>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ref.h"
#include "base/numerics/safe_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/task_environment.h"
#include "base/test/test_timeouts.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/manual_control.h"
#include "remote_desktop/host/session_files.h"
#include "remoting/protocol/input_event_tracker.h"
#include "remoting/protocol/input_filter.h"
#include "remoting/proto/event.pb.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remoting/base/compound_buffer.h"
#include "remoting/proto/control.pb.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

// Exercise the same adapted controller as the native dialogs, without a
// desktop.
#include "remote_desktop/tests/continue_controller.inc"

namespace remoting {
namespace {
class Session final : public ClientSessionControl {
 public:
  Session() = default;
  ~Session() override = default;
  const std::string& client_jid() const override { return name_; }
  void DisconnectSession(ErrorCode error,
                         std::string_view,
                         const SourceLocation&) override {
    ASSERT_TRUE(error == ErrorCode::MAX_SESSION_LENGTH);
    ASSERT_TRUE(paused && !disconnected);
    disconnected = true;
    weak.InvalidateWeakPtrs();
    files.reset();
  }
  void OnLocalPointerMoved(const webrtc::DesktopVector&,
                           ui::EventType) override {}
  void OnLocalKeyPressed(uint32_t) override {}
  void OnDesktopDisplayChanged(
      std::unique_ptr<protocol::VideoLayout>) override {}
#ifdef WRD_DELAYED_CONFIRMATION
  void OnMicrophoneControl(const protocol::MicrophoneControl&) override {}
#endif
  void SetDisableInputs(bool value) override {
    ASSERT_TRUE(!disconnected && paused != value);
    paused = value;
    if (renewal_filter)
      renewal_filter->set_enabled(!paused);
  }
  std::string name_;
  raw_ptr<protocol::InputFilter> renewal_filter = nullptr;
  bool paused = false;
  bool disconnected = false;
  std::unique_ptr<remote_desktop::HostSessionFiles> files;
  base::WeakPtrFactory<Session> weak{this};
};

class Prompt final : public WRDContinueWindow {
 public:
  void ShowUi() override {
    ASSERT_TRUE(!visible);
    visible = true;
  }
  void HideUi() override {
    ASSERT_TRUE(visible);
    visible = false;
  }
#ifdef WRD_DELAYED_CONFIRMATION
  void SetButtonsEnabled(bool value) override { enabled = value; }
#endif
  bool visible = false;
  bool enabled = true;
};

// Keep the actual receiver, conversation card and both timer callbacks.
// Substitute only the incoming transport and the local destination picker.
namespace rd = remote_desktop;
struct Transfer {
  bool approved = false;
  bool rejected = false;
  bool saved = false;
  unsigned credits = 0;
};

constexpr size_t kBytes = 513;

class FileOffer final : public rd::UploadPipe {
 public:
  explicit FileOffer(Transfer& transfer) : transfer_(transfer) {}
  void Start(EventHandler* handler) override {
    receiver_ = handler;
    handler->OnMessagePipeOpen();
    rd::UploadPacket packet;
    auto* offer = packet.mutable_file()->mutable_metadata();
    offer->set_filename("pending.bin");
    offer->set_size(kBytes);
    Deliver(packet);
  }

  void Send(google::protobuf::MessageLite* message,
            base::OnceClosure done) override {
    const auto& packet = *static_cast<rd::UploadPacket*>(message);
    ASSERT_TRUE(!transfer_->rejected && !transfer_->saved);
    if (packet.file().has_error()) {
      ASSERT_TRUE(!transfer_->approved);
      ASSERT_EQ(packet.file().error().type(),
                protocol::FileTransfer::Error::CANCELED);
      transfer_->rejected = true;
    } else if (packet.has_received_bytes()) {
      // Continuing the session alone must never grant the first credit.
      ASSERT_TRUE(transfer_->approved);
      rd::UploadPacket next;
      if (transfer_->credits++ == 0) {
        ASSERT_EQ(packet.received_bytes(), 0u);
        next.mutable_file()->mutable_data()->set_data(std::string(kBytes, 'x'));
      } else {
        ASSERT_EQ(transfer_->credits, 2u);
        ASSERT_EQ(packet.received_bytes(), kBytes);
        next.mutable_file()->mutable_end();
      }
      Deliver(next);
    } else {
      ASSERT_TRUE(transfer_->approved && packet.file().has_success());
      ASSERT_EQ(transfer_->credits, 2u);
      transfer_->saved = true;
    }
    if (done) {
      std::move(done).Run();
    }
  }

 private:
  void Deliver(const rd::UploadPacket& packet) {
    const auto bytes = packet.SerializeAsString();
    auto buffer = std::make_unique<CompoundBuffer>();
    buffer->AppendCopyOf(bytes.data(), base::checked_cast<int>(bytes.size()));
    buffer->Lock();
    receiver_->OnMessageReceived(std::move(buffer));
  }
  const raw_ref<Transfer> transfer_;
  raw_ptr<EventHandler> receiver_ = nullptr;
};

struct Selection {
  rd::UploadDialog::Picked picked;
  base::OnceClosure cancel;
  bool open = false;
};

class Picker final : public rd::UploadDialog {
 public:
  explicit Picker(Selection& selection) : selection_(selection) {}
  ~Picker() override { selection_->open = false; }
  void Show(bool sender,
            std::string name,
            uint64_t size,
            Picked picked,
            base::OnceClosure cancel) override {
    ASSERT_TRUE(!sender && name == "pending.bin" && size == kBytes);
    ASSERT_TRUE(!selection_->open);
    selection_->open = true;
    selection_->picked = std::move(picked);
    selection_->cancel = std::move(cancel);
  }
  void Progress(uint64_t, uint64_t) override {
    FAIL() << "unexpected picker progress";
  }

 private:
  const raw_ref<Selection> selection_;
};

enum class Decision {
  kReject,
  kRejectAfterRenewal,
  kExpireBeforePicker,
  kCancelPicker,
  kExpire,
  kSaveFirst,
  kContinueFirst
};

class ContinueSharing : public testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rd::prefs::ApproveSharing(GetParam()));
    ASSERT_EQ(rd::prefs::ApprovedMinutes(), interval().InMinutes());
  }

  void TearDown() override {
    rd::HostSessionFiles::Configure(nullptr, {});
    tasks_.RunUntilIdle();
  }

  base::TimeDelta interval() const {
    constexpr std::array<int, 3> kMinutes{15, 30, 60};
    return base::Minutes(kMinutes.at(GetParam()));
  }

  void Advance(base::TimeDelta delta) { tasks_.FastForwardBy(delta); }
  void CheckPendingFile(Decision decision);

  base::test::TaskEnvironment tasks_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME,
      base::test::TaskEnvironment::ThreadPoolExecutionMode::QUEUED};
};

void ContinueSharing::CheckPendingFile(Decision decision) {
  base::ScopedTempDir directory;
  ASSERT_TRUE(directory.CreateUniqueTempDir());
  auto output = directory.GetPath().AppendASCII("received.bin");
  Transfer transfer;
  bool file_paused = false;
  Selection selection;
  Session session;
  Prompt prompt;
  auto pause = std::make_shared<rd::HostInputPause>(base::BindRepeating(
      [](bool* paused, bool value) { *paused = value; }, &file_paused));
  auto picker = base::BindRepeating(
      [](Selection* choice) -> std::unique_ptr<rd::UploadDialog> {
        return std::make_unique<Picker>(*choice);
      },
      &selection);
  auto dialogs = base::BindRepeating(&rd::MakeConversationDialog, picker);
  rd::HostSessionFiles::Configure(
      base::SingleThreadTaskRunner::GetCurrentDefault(), dialogs);
  session.files = std::make_unique<rd::HostSessionFiles>(
      base::BindRepeating(&rd::HostInputPause::File, pause),
      rd::HostSessionFiles::OpenChannel(), dialogs);
  prompt.Start(session.weak.GetWeakPtr());
  Advance(interval() - base::Seconds(1));
  session.files->Receive(rd::kUploadCapability,
                         std::make_unique<FileOffer>(transfer));
  tasks_.RunUntilIdle();
  auto& panel = rd::Conversation::Get();
  rd::Conversation::View view;
  ASSERT_TRUE(panel.Read(0, &view) && view.can_accept && view.can_cancel);
  ASSERT_TRUE(file_paused && !session.paused && !selection.open);
  const auto id = view.file_id;
  const bool opened = decision != Decision::kReject &&
                      decision != Decision::kRejectAfterRenewal &&
                      decision != Decision::kExpireBeforePicker;
  if (opened) {
    panel.FileAction(id, true);
    tasks_.RunUntilIdle();
    ASSERT_TRUE(selection.open && file_paused);
  }
  Advance(base::Seconds(1));
  ASSERT_TRUE(session.paused && prompt.visible && file_paused &&
              !transfer.rejected);
  Advance(base::Seconds(2));
  if (decision == Decision::kReject) {
    panel.FileAction(id, false);
    tasks_.RunUntilIdle();
    ASSERT_TRUE(transfer.rejected && !file_paused && session.paused &&
                prompt.visible);
    prompt.ContinueSession();
  } else if (decision == Decision::kRejectAfterRenewal) {
    prompt.ContinueSession();
    EXPECT_FALSE(session.paused);
    EXPECT_TRUE(file_paused);
    panel.FileAction(id, false);
    tasks_.RunUntilIdle();
    EXPECT_TRUE(transfer.rejected);
  } else if (decision == Decision::kCancelPicker) {
    prompt.ContinueSession();
    ASSERT_TRUE(!session.paused && file_paused && selection.open);
    std::move(selection.cancel).Run();
    ASSERT_TRUE(transfer.rejected);
  } else if (decision == Decision::kSaveFirst ||
             decision == Decision::kContinueFirst) {
    const bool save_first = decision == Decision::kSaveFirst;
    if (!save_first) {
      prompt.ContinueSession();
      ASSERT_TRUE(!session.paused && file_paused && selection.open);
    }
    ASSERT_TRUE(!transfer.credits && !base::PathExists(output));
    transfer.approved = true;
    std::move(selection.picked).Run(output);
    ASSERT_TRUE(!file_paused && session.paused == save_first);
    tasks_.RunUntilIdle();
    ASSERT_TRUE(transfer.saved && !transfer.rejected);
    std::string bytes;
    ASSERT_TRUE(base::ReadFileToString(output, &bytes));
    ASSERT_EQ(bytes, std::string(kBytes, 'x'));
    if (save_first) {
      ASSERT_TRUE(session.paused && prompt.visible);
      prompt.ContinueSession();
    }
  } else {
    Advance(base::Seconds(297));
    ASSERT_TRUE(!session.disconnected && selection.open == opened &&
                file_paused);
    Advance(base::Seconds(1));
    ASSERT_TRUE(session.disconnected && !selection.open && !transfer.rejected);
    if (opened) {
      ASSERT_TRUE(selection.picked.IsCancelled() &&
                  selection.cancel.IsCancelled());
      std::move(selection.picked).Run(base::FilePath());
      std::move(selection.cancel).Run();
    }
    prompt.ContinueSession();
    ASSERT_TRUE(session.paused && !transfer.rejected);
  }
  panel.FileAction(id, true);
  tasks_.RunUntilIdle();
  ASSERT_TRUE(panel.Read(view.revision, &view));
  ASSERT_TRUE(!view.can_accept && !view.can_cancel && !view.file_id);
  ASSERT_TRUE(!selection.open && !file_paused);
  if (!transfer.approved) {
    ASSERT_TRUE(!transfer.credits && !transfer.saved &&
                base::IsDirectoryEmpty(directory.GetPath()));
  }
  ASSERT_EQ(session.paused, decision == Decision::kExpire ||
                                decision == Decision::kExpireBeforePicker);
}

TEST_P(ContinueSharing, ReceiverDeclinesBeforeRenewal) {
  CheckPendingFile(Decision::kReject);
}
TEST_P(ContinueSharing, ReceiverDeclinesAfterRenewal) {
  CheckPendingFile(Decision::kRejectAfterRenewal);
}
TEST_P(ContinueSharing, CancelPickerAfterRenewal) {
  CheckPendingFile(Decision::kCancelPicker);
}
TEST_P(ContinueSharing, SaveBeforeRenewal) {
  CheckPendingFile(Decision::kSaveFirst);
}
TEST_P(ContinueSharing, SaveAfterRenewal) {
  CheckPendingFile(Decision::kContinueFirst);
}
TEST_P(ContinueSharing, ExpirePendingOffer) {
  CheckPendingFile(Decision::kExpireBeforePicker);
}
TEST_P(ContinueSharing, ExpirePickerAndIgnoreLateCallbacks) {
  CheckPendingFile(Decision::kExpire);
}

TEST_P(ContinueSharing, RenewTwiceThenExpireAtFiveMinutes) {
  Session session;
  Prompt prompt;
  prompt.Start(session.weak.GetWeakPtr());
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    Advance(interval() - base::Milliseconds(1));
    EXPECT_FALSE(session.paused);
    EXPECT_FALSE(prompt.visible);
    Advance(base::Milliseconds(1));
    ASSERT_TRUE(session.paused && prompt.visible);
#ifdef WRD_DELAYED_CONFIRMATION
    EXPECT_FALSE(prompt.enabled);
    Advance(base::Milliseconds(1999));
    prompt.ContinueSession();
    prompt.DisconnectSession();
    EXPECT_TRUE(session.paused && prompt.visible);
    EXPECT_FALSE(session.disconnected);
    EXPECT_FALSE(prompt.enabled);
    Advance(base::Milliseconds(1));
#else
    Advance(base::Seconds(2));
#endif
    EXPECT_TRUE(prompt.enabled);
    Advance(base::Minutes(5) - base::Seconds(2) - base::Milliseconds(1));
    ASSERT_FALSE(session.disconnected);
    if (i != 2) {
      prompt.ContinueSession();
      ASSERT_FALSE(session.paused || prompt.visible);
    }
  }
  Advance(base::Milliseconds(1));
  EXPECT_TRUE(session.disconnected);
  prompt.ContinueSession();
  Advance(interval());
  EXPECT_TRUE(session.paused);
}

TEST_P(ContinueSharing, StopFromPromptCancelsTimeout) {
  Session session;
  Prompt prompt;
  prompt.Start(session.weak.GetWeakPtr());
  Advance(interval() + base::Seconds(2));
  ASSERT_TRUE(prompt.visible && session.paused && prompt.enabled);
  prompt.DisconnectSession();
  ASSERT_TRUE(session.disconnected);
  Advance(base::Minutes(5));
}

TEST(SharingReminder, UnlimitedDoesNotArmTimersOrChangeTheNextApproval) {
  base::test::TaskEnvironment tasks{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  ASSERT_TRUE(rd::prefs::ApproveSharing(rd::prefs::kUnlimitedReminder));
  EXPECT_EQ(rd::prefs::ApprovedMinutes(), 0);
  EXPECT_FALSE(rd::prefs::CanWrite());
  {
    Session session;
    Prompt prompt;
    prompt.Start(session.weak.GetWeakPtr());
    tasks.FastForwardBy(base::Days(7));
    EXPECT_FALSE(prompt.visible || session.paused || session.disconnected);

    bool gated = false;
    rd::HostInputPause inputs(base::BindRepeating(
        [](bool* gate, bool value) { *gate = value; }, &gated));
    inputs.Manual(true);
    tasks.FastForwardBy(base::Hours(24));
    EXPECT_TRUE(gated);
    EXPECT_FALSE(prompt.visible || session.paused || session.disconnected);
    inputs.Manual(false);
    EXPECT_FALSE(gated);
    session.weak.InvalidateWeakPtrs();
  }

  ASSERT_TRUE(rd::prefs::ApproveSharing(1));
  Session next;
  Prompt timed;
  timed.Start(next.weak.GetWeakPtr());
  tasks.FastForwardBy(base::Minutes(30));
  EXPECT_TRUE(timed.visible && next.paused);
  tasks.FastForwardBy(base::Minutes(5));
  EXPECT_TRUE(next.disconnected);
}

TEST_P(ContinueSharing, EndedSessionCannotShowPrompt) {
  Session session;
  Prompt prompt;
  prompt.Start(session.weak.GetWeakPtr());
  session.weak.InvalidateWeakPtrs();
  Advance(interval());
  EXPECT_FALSE(prompt.visible || session.paused);
}

TEST_P(ContinueSharing, DestroyingPromptCancelsBothTimers) {
  Session session;
  {
    Prompt prompt;
    prompt.Start(session.weak.GetWeakPtr());
    Advance(interval());
    ASSERT_TRUE(session.paused);
  }
  Advance(base::Minutes(6));
  EXPECT_FALSE(session.disconnected);
}

INSTANTIATE_TEST_SUITE_P(Reminder,
                         ContinueSharing,
                         testing::Values(0, 1, 2),
                         [](const testing::TestParamInfo<int>& info) {
                           return "Minutes" +
                                  std::to_string(
                                      rd::prefs::ReminderMinutes(info.param));
                         });

class InputSink final : public protocol::InputStub {
 public:
  void InjectKeyEvent(const protocol::KeyEvent& event) override {
    keys += event.pressed() ? "D" : "U";
  }
  void InjectMouseEvent(const protocol::MouseEvent& event) override {
    buttons += event.button_down() ? "D" : "U";
  }
  void InjectTextEvent(const protocol::TextEvent&) override { ++texts; }
  void InjectTouchEvent(const protocol::TouchEvent&) override {}
  std::string keys, buttons;
  int texts = 0;
};

TEST_P(ContinueSharing, LocalPauseWithoutOptionalChannels) {
  for (int last = 0; last < 4; ++last) {
    SCOPED_TRACE(last);
    InputSink sink;
    protocol::InputEventTracker tracker(&sink);
    protocol::InputFilter controls(&tracker);
    protocol::InputFilter renewal(&controls);
    Session session;
    session.renewal_filter = &renewal;
    Prompt prompt;
    prompt.Start(session.weak.GetWeakPtr());
    rd::HostInputPause::Install(&session, base::BindRepeating(
        &rd::HostInputPause::Gate, std::ref(tracker), std::ref(controls)));
    auto inputs = rd::HostInputPause::Current();
    auto& indicator = rd::ManualControl::Get();
    EXPECT_FALSE(indicator.paused());
    protocol::KeyEvent key;
    key.set_usb_keycode(0x070004);
    key.set_pressed(true);
    protocol::MouseEvent mouse;
    mouse.set_button(protocol::MouseEvent::BUTTON_LEFT);
    mouse.set_button_down(true);
    mouse.set_x(42);
    mouse.set_y(35);
    auto send = [&] {
      renewal.InjectKeyEvent(key);
      renewal.InjectMouseEvent(mouse);
      renewal.InjectTextEvent(protocol::TextEvent());
    };
    send();
    indicator.Toggle();
    tasks_.RunUntilIdle();
    EXPECT_EQ(sink.keys, "DU");
    EXPECT_EQ(sink.buttons, "DU");
    inputs->Editing(true);
    inputs->File(true);
    Advance(interval() + base::Seconds(2));
    EXPECT_TRUE(session.paused && indicator.paused());
    for (int i = 1; i <= 4; ++i) {
      send();
      switch ((last + i) % 4) {
        case 0: indicator.Toggle(); break;
        case 1: inputs->Editing(false); break;
        case 2: inputs->File(false); break;
        case 3: prompt.ContinueSession(); break;
      }
      tasks_.RunUntilIdle();
      EXPECT_EQ(sink.keys, "DU");
      EXPECT_EQ(sink.buttons, "DU");
      EXPECT_EQ(sink.texts, 1);
      EXPECT_EQ(controls.enabled() && renewal.enabled(), i == 4);
    }
    send();
    EXPECT_EQ(sink.keys, "DUD");
    EXPECT_EQ(sink.buttons, "DUD");
    EXPECT_EQ(sink.texts, 2);
    indicator.Toggle();
    Advance(interval() + base::Minutes(5));
    EXPECT_TRUE(session.disconnected);
    indicator.Toggle();
    rd::HostInputPause::Uninstall(&session);
    tasks_.RunUntilIdle();
    EXPECT_FALSE(indicator.paused());
    EXPECT_FALSE(controls.enabled());
    EXPECT_EQ(sink.keys, "DUDU");
    EXPECT_EQ(sink.buttons, "DUDU");
  }
}

TEST(HostInputPauseTest, EditingAndFileMustBothFinish) {
  testing::StrictMock<testing::MockFunction<void(bool)>> apply;
  rd::HostInputPause pause(
      base::BindRepeating([](testing::MockFunction<void(bool)>* callback,
                             bool value) { callback->Call(value); },
                          base::Unretained(&apply)));
  for (bool first : {true, false}) {
    testing::InSequence order;
    EXPECT_CALL(apply, Call(true));
    EXPECT_CALL(apply, Call(false));
    pause.File(true);
    pause.Editing(true);
    if (first) {
      pause.File(false);
      pause.Editing(false);
    } else {
      pause.Editing(false);
      pause.File(false);
    }
  }
}
}  // namespace
}  // namespace remoting

int main(int argc, char** argv) {
  testing::InitGoogleMock(&argc, argv);
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  TestTimeouts::Initialize();
  CHECK(remote_desktop::InitializeSessionIcu());
  base::ScopedTempDir dir;
  CHECK(dir.CreateUniqueTempDir());
  CHECK_EQ(setenv("XDG_CONFIG_HOME", dir.GetPath().value().c_str(), 1), 0);
  return RUN_ALL_TESTS();
}
