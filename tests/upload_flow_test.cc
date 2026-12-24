// Exercise the actual file worker and protocol. Only the two ordered pipes
// and the file choices are simulated.
#include <algorithm>
#include <signal.h>
#include <sys/resource.h>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ref.h"
#include "base/numerics/safe_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/task_environment.h"
#include "base/test/test_timeouts.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/shared/conversation.h"
#include "remote_desktop/shared/upload.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remoting/base/compound_buffer.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace remote_desktop {
namespace {

constexpr auto kOneWay = base::Milliseconds(50);
constexpr size_t kBenchmarkSize = 8 * 1024 * 1024;

struct Endpoint {
  base::FilePath path;
  raw_ptr<UploadPipe::EventHandler> handler = nullptr;
  base::OnceCallback<void(base::FilePath)> approve;
  bool wait_for_approval = false;
  bool saving = false;
  uint64_t confirmed = 0;
  std::string result;
  UploadDialog::Failure failure = UploadDialog::Failure::kNone;
  base::FilePath saved;
  base::TimeTicks finished;
};

class Picker final : public UploadDialog {
 public:
  explicit Picker(Endpoint& endpoint) : endpoint_(endpoint) {}
  void Show(bool,
            std::string,
            uint64_t,
            Picked picked,
            base::OnceClosure) override {
    if (endpoint_->wait_for_approval) {
      endpoint_->approve = std::move(picked);
    } else {
      std::move(picked).Run(endpoint_->path);
    }
  }
  void Progress(uint64_t bytes, uint64_t size) override {
    EXPECT_GE(bytes, endpoint_->confirmed);
    EXPECT_LE(bytes, size);
    endpoint_->confirmed = bytes;
  }
  void Saving() override {
    EXPECT_TRUE(endpoint_->result.empty());
    endpoint_->saving = true;
  }
  void Outcome(std::string_view result, Failure failure,
               const base::FilePath& saved) override {
    endpoint_->failure = failure;
    endpoint_->saved = saved;
    Result(result);
  }
  void Result(std::string_view result) override {
    endpoint_->result = result;
    endpoint_->finished = base::TimeTicks::Now();
  }

 private:
  const raw_ref<Endpoint> endpoint_;
};

Upload::DialogFactory Pick(Endpoint& end) {
  return base::BindRepeating(
      [](Endpoint* e) -> std::unique_ptr<UploadDialog> {
        return std::make_unique<Picker>(*e);
      },
      &end);
}

void Deliver(UploadPipe::EventHandler* handler, const std::string& data) {
  auto buffer = std::make_unique<remoting::CompoundBuffer>();
  buffer->AppendCopyOf(data.data(), base::checked_cast<int>(data.size()));
  buffer->Lock();
  handler->OnMessageReceived(std::move(buffer));
}

struct Link {
  Endpoint source;
  Endpoint destination;
  bool legacy_sender = false;
  bool legacy_receiver = false;
  bool withhold_acks = false;
  uint64_t sent = 0;
  uint64_t peak_pending = 0;
  base::WeakPtrFactory<Link> weak{this};

  void Receive(bool to_sender, std::string data) {
    auto& target = to_sender ? source : destination;
    if (target.handler) {
      Deliver(target.handler, data);
    }
  }
};

class Pipe final : public UploadPipe {
 public:
  Pipe(Link& link, bool sender) : link_(link), sender_(sender) {}
  ~Pipe() override { local().handler = nullptr; }
  void Start(EventHandler* handler) override {
    local().handler = handler;
    handler->OnMessagePipeOpen();
  }
  void Send(google::protobuf::MessageLite* message,
            base::OnceClosure done) override {
    auto packet = *static_cast<UploadPacket*>(message);
    // A v1 peer only understands the original oneof.
    if (sender_ ? link_->legacy_sender : link_->legacy_receiver) {
      packet.clear_window_chunks();
    }
    if (link_->withhold_acks && packet.received_bytes()) {
      return;
    }
    if (packet.file().has_data()) {
      link_->sent += packet.file().data().data().size();
      link_->peak_pending =
          std::max(link_->peak_pending, link_->sent - link_->source.confirmed);
    }
    if (packet.file().has_end()) {
      EXPECT_EQ(link_->source.confirmed, link_->sent);
      EXPECT_EQ(link_->destination.confirmed, link_->sent);
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&Link::Receive, link_->weak.GetWeakPtr(), !sender_,
                       packet.SerializeAsString()),
        kOneWay);
    if (done) {
      std::move(done).Run();
    }
  }

 private:
  Endpoint& local() { return sender_ ? link_->source : link_->destination; }
  const raw_ref<Link> link_;
  const bool sender_;
};

class UploadFlow : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.CreateUniqueTempDir());
    link_.source.path = dir_.GetPath().AppendASCII("source.bin");
    link_.destination.path = dir_.GetPath().AppendASCII("saved.bin");
  }
  void Start(size_t size) {
    data_.resize(size);
    for (size_t i = 0; i < size; ++i) {
      data_[i] = static_cast<char>((i * 37 + i / kUploadChunk) % 251);
    }
    ASSERT_TRUE(base::WriteFile(link_.source.path, data_));
    start_ = base::TimeTicks::Now();
    receiver_.Attach(std::make_unique<Pipe>(link_, false));
    sender_.Attach(std::make_unique<Pipe>(link_, true));
    tasks_.RunUntilIdle();
  }
  void VerifySaved() {
    EXPECT_TRUE(link_.source.saving);
    EXPECT_TRUE(link_.destination.saving);
    ASSERT_EQ(link_.source.result, "UPLOAD_SENT");
    ASSERT_EQ(link_.destination.result, "UPLOAD_SAVED");
    EXPECT_EQ(link_.destination.saved, link_.destination.path);
    EXPECT_TRUE(link_.source.saved.empty());
    ASSERT_EQ(link_.source.confirmed, data_.size());
    ASSERT_EQ(link_.destination.confirmed, data_.size());
    std::string saved;
    ASSERT_TRUE(base::ReadFileToString(link_.destination.path, &saved));
    EXPECT_TRUE(data_ == saved);
  }
  void VerifyClean() {
    tasks_.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(link_.destination.path));
    base::FileEnumerator parts(dir_.GetPath(), false,
                               base::FileEnumerator::FILES,
                               FILE_PATH_LITERAL("*.part"));
    EXPECT_TRUE(parts.Next().empty());
  }
  base::test::TaskEnvironment tasks_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME,
      base::test::TaskEnvironment::ThreadPoolExecutionMode::QUEUED};
  base::ScopedTempDir dir_;
  std::string data_;
  base::TimeTicks start_;
  Link link_;
  Upload sender_{true, {}, Pick(link_.source)};
  Upload receiver_{false, {}, Pick(link_.destination)};
};

TEST_F(UploadFlow, LegacyStopAndWait) {
  link_.legacy_receiver = true;
  Start(kBenchmarkSize);
  tasks_.FastForwardBy(base::Seconds(35));
  VerifySaved();
  auto elapsed = link_.source.finished - start_;
  RecordProperty("elapsed_ms", elapsed.InMilliseconds());
  EXPECT_EQ(link_.peak_pending, kUploadChunk);
  EXPECT_EQ(elapsed, (kBenchmarkSize / kUploadChunk + 2) * 2 * kOneWay);
}

TEST_F(UploadFlow, LegacySenderNeverReceivesExtraCredit) {
  link_.legacy_sender = true;
  Start(5 * kUploadChunk + 17);
  tasks_.FastForwardBy(base::Seconds(2));
  VerifySaved();
  EXPECT_EQ(link_.peak_pending, kUploadChunk);
}

TEST_F(UploadFlow, WindowAt100msRtt) {
  Start(kBenchmarkSize);
  tasks_.FastForwardBy(base::Seconds(35));
  VerifySaved();
  auto elapsed = link_.source.finished - start_;
  RecordProperty("elapsed_ms", elapsed.InMilliseconds());
  RecordProperty("peak_unconfirmed_bytes", link_.peak_pending);
  EXPECT_EQ(link_.peak_pending, kUploadWindowChunks * kUploadChunk);
  EXPECT_LE(elapsed, (kBenchmarkSize / kUploadChunk + 2) * kOneWay);
}

TEST_F(UploadFlow, OnlySendAfterApprovalAndWaitForReceipt) {
  link_.destination.wait_for_approval = true;
  Start(2 * kUploadChunk + 7);
  tasks_.FastForwardBy(base::Seconds(2));
  ASSERT_TRUE(link_.destination.approve);
  EXPECT_EQ(link_.sent, 0u);
  std::move(link_.destination.approve).Run(link_.destination.path);
  tasks_.FastForwardBy(3 * kOneWay);
  EXPECT_TRUE(link_.source.saving);
  EXPECT_TRUE(link_.source.result.empty());
  EXPECT_FALSE(base::PathExists(link_.destination.path));
  tasks_.FastForwardBy(kOneWay);
  EXPECT_TRUE(link_.destination.saving);
  EXPECT_EQ(link_.destination.result, "UPLOAD_SAVED");
  EXPECT_TRUE(link_.source.result.empty());
  tasks_.FastForwardBy(kOneWay);
  VerifySaved();
}

TEST_F(UploadFlow, EmptyFileStillRequiresCommitAndReceipt) {
  Start(0);
  tasks_.FastForwardBy(2 * kOneWay);
  EXPECT_TRUE(link_.source.saving);
  EXPECT_TRUE(link_.source.result.empty());
  EXPECT_FALSE(base::PathExists(link_.destination.path));
  tasks_.FastForwardBy(2 * kOneWay);
  VerifySaved();
}

TEST_F(UploadFlow, CollisionAtCommitCannotReportSuccess) {
  Start(kUploadChunk + 1);
  tasks_.FastForwardBy(4 * kOneWay);
  ASSERT_TRUE(link_.source.saving);
  ASSERT_TRUE(base::WriteFile(link_.destination.path, "keep"));
  tasks_.FastForwardBy(2 * kOneWay);
  EXPECT_TRUE(link_.destination.saving);
  EXPECT_EQ(link_.destination.failure, UploadDialog::Failure::kSave);
  EXPECT_TRUE(link_.destination.saved.empty());
  EXPECT_EQ(link_.source.failure, UploadDialog::Failure::kNone);
  EXPECT_EQ(link_.destination.result, "UPLOAD_ERROR");
  EXPECT_EQ(link_.source.result, "UPLOAD_ERROR");
  std::string data;
  ASSERT_TRUE(base::ReadFileToString(link_.destination.path, &data));
  EXPECT_EQ(data, "keep");
}

TEST_F(UploadFlow, PendingWritesAreBoundedEvenForMisbehavingPeers) {
  Start(2 * kUploadWindowChunks * kUploadChunk);
  tasks_.FastForwardBy(kOneWay);
  // QUEUED keeps the file worker stopped during this entire burst.
  UploadPacket data;
  data.mutable_file()->mutable_data()->set_data("x");
  for (uint32_t i = 0; i < kUploadWindowChunks; ++i) {
    Deliver(link_.destination.handler, data.SerializeAsString());
    ASSERT_TRUE(receiver_.active());
  }
  EXPECT_EQ(link_.destination.confirmed, 0u);
  Deliver(link_.destination.handler, data.SerializeAsString());
  EXPECT_EQ(link_.destination.result, "UPLOAD_ERROR");
  VerifyClean();
}

TEST_F(UploadFlow, OneWriteAcknowledgementReopensOnlyOneSlot) {
  link_.withhold_acks = true;
  Start(16 * kUploadChunk);
  tasks_.FastForwardBy(base::Seconds(1));
  ASSERT_EQ(link_.sent, kUploadWindowChunks * kUploadChunk);
  UploadPacket ack;
  ack.set_received_bytes(kUploadChunk);
  Deliver(link_.source.handler, ack.SerializeAsString());
  tasks_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(link_.sent, (kUploadWindowChunks + 1) * kUploadChunk);
  EXPECT_EQ(link_.peak_pending, kUploadWindowChunks * kUploadChunk);
  EXPECT_EQ(link_.source.confirmed, kUploadChunk);
  // A repeated acknowledgement cannot be used for another slot.
  Deliver(link_.source.handler, ack.SerializeAsString());
  tasks_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(link_.source.result, "UPLOAD_ERROR");
  EXPECT_EQ(link_.destination.result, "UPLOAD_ERROR");
  VerifyClean();
}

TEST_F(UploadFlow, CannotSkipAnAcknowledgement) {
  Start(2 * kUploadWindowChunks * kUploadChunk);
  tasks_.FastForwardBy(2 * kOneWay);
  ASSERT_GT(link_.sent, kUploadChunk);
  UploadPacket ack;
  ack.set_received_bytes(2 * kUploadChunk);
  Deliver(link_.source.handler, ack.SerializeAsString());
  EXPECT_EQ(link_.source.result, "UPLOAD_ERROR");
  tasks_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(link_.destination.result, "UPLOAD_ERROR");
  VerifyClean();
}

TEST_F(UploadFlow, RejectWindowIncreaseAfterApproval) {
  Start(10 * kUploadChunk);
  tasks_.FastForwardBy(2 * kOneWay);
  UploadPacket ack;
  ack.set_received_bytes(kUploadChunk);
  ack.set_window_chunks(20);
  Deliver(link_.source.handler, ack.SerializeAsString());
  EXPECT_EQ(link_.source.result, "UPLOAD_ERROR");
  tasks_.FastForwardBy(base::Seconds(1));
  VerifyClean();
}

TEST_F(UploadFlow, NoEndWhileWritesPending) {
  Start(1);
  tasks_.FastForwardBy(kOneWay);
  UploadPacket packet;
  packet.mutable_file()->mutable_data()->set_data("x");
  Deliver(link_.destination.handler, packet.SerializeAsString());
  packet.mutable_file()->mutable_end();
  Deliver(link_.destination.handler, packet.SerializeAsString());
  EXPECT_EQ(link_.destination.result, "UPLOAD_ERROR");
  VerifyClean();
}

TEST_F(UploadFlow, SavedButReceiptLost) {
  Start(1);
  tasks_.FastForwardBy(5 * kOneWay);
  ASSERT_EQ(link_.destination.result, "UPLOAD_SAVED");
  ASSERT_TRUE(link_.source.saving);
  ASSERT_TRUE(link_.source.result.empty());
  link_.source.handler->OnMessagePipeClosed();
  tasks_.FastForwardBy(kOneWay);
  EXPECT_EQ(link_.source.result, "UPLOAD_UNCONFIRMED");
  EXPECT_TRUE(base::PathExists(link_.destination.path));
}

TEST_F(UploadFlow, LegacyCancelIsDefinitive) {
  link_.legacy_receiver = true;
  Start(0);
  tasks_.FastForwardBy(2 * kOneWay);
  ASSERT_TRUE(link_.source.saving);
  UploadPacket packet;
  packet.mutable_file()->mutable_error()->set_type(
      remoting::protocol::FileTransfer::Error::CANCELED);
  Deliver(link_.source.handler, packet.SerializeAsString());
  link_.source.handler->OnMessagePipeClosed();
  EXPECT_EQ(link_.source.result, "UPLOAD_CANCELED");
  EXPECT_EQ(link_.source.failure, UploadDialog::Failure::kNone);
}

TEST_F(UploadFlow, TruncatedSourceIsLocalReadFailure) {
  Start(10);
  ASSERT_TRUE(base::WriteFile(link_.source.path, "x"));
  tasks_.FastForwardBy(4 * kOneWay);
  EXPECT_EQ(link_.source.failure, UploadDialog::Failure::kRead);
  EXPECT_EQ(link_.destination.failure, UploadDialog::Failure::kNone);
  EXPECT_EQ(link_.destination.result, "UPLOAD_ERROR");
  VerifyClean();
}

TEST_F(UploadFlow, LocalWriteFailureDoesNotPublish) {
  // Keep the original input intact and force the final write to fail on disk.
  constexpr rlim_t limit = 1024 * 1024;
  Start(limit + 1);
  struct rlimit old;
  ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &old), 0);
  const struct rlimit capped = {limit, old.rlim_max};
  auto previous = signal(SIGXFSZ, SIG_IGN);
  ASSERT_NE(previous, SIG_ERR);
  const int changed = setrlimit(RLIMIT_FSIZE, &capped);
  if (!changed)
    tasks_.FastForwardBy(base::Seconds(3));
  EXPECT_EQ(setrlimit(RLIMIT_FSIZE, &old), 0);
  EXPECT_NE(signal(SIGXFSZ, previous), SIG_ERR);
  ASSERT_EQ(changed, 0);
  EXPECT_EQ(link_.destination.failure, UploadDialog::Failure::kWrite);
  EXPECT_EQ(link_.source.failure, UploadDialog::Failure::kNone);
  EXPECT_EQ(link_.source.result, "UPLOAD_ERROR");
  VerifyClean();
}

TEST_F(UploadFlow, RevealOnlyLocallyCommittedFilesInCurrentHistory) {
  Conversation model;
  model.SetSender(base::BindRepeating([](std::string) {}));
  auto path = link_.destination.path;
  ASSERT_TRUE(base::WriteFile(path, "x"));
  auto saved = [&](bool sender) {
    auto id = model.StartFile(sender, "offered", 1, {}, {});
    model.FileStatus(id, l10n::Id::kSaved, Conversation::FilePhase::kSaved, 0, path);
    return id;
  };
  auto invalid = [](const base::FilePath&) {
    ADD_FAILURE() << "unexpected reveal";
    return false;
  };
  model.RevealFile(saved(true), invalid);
  auto id = saved(false);
  Conversation::View view;
  ASSERT_TRUE(model.Read(0, &view));
  ASSERT_TRUE(view.entries.back().can_reveal);
  EXPECT_EQ(view.entries.back().text, "saved.bin");
  EXPECT_EQ(view.entries.back().Body().find(path.DirName().value()), std::string::npos);
  model.RevealFile(id, [](const base::FilePath& actual) {
    EXPECT_EQ(actual.BaseName().value(), "saved.bin");
    return false;
  });
  ASSERT_TRUE(model.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kFolderFailed);
  model.RevealFile(id, [](const base::FilePath& actual) {
    EXPECT_EQ(actual.BaseName().value(), "saved.bin");
    return true;
  });
  ASSERT_TRUE(model.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kSaved);
  ASSERT_TRUE(base::DeleteFile(path));
  model.RevealFile(id, invalid);
  ASSERT_TRUE(model.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kSavedMissing);
  EXPECT_FALSE(view.entries.back().can_reveal);
  ASSERT_TRUE(base::WriteFile(path, "new"));
  model.RevealFile(id, invalid);
  const auto evicted = saved(false);
  for (int i = 0; i < 128; ++i)
    model.Incoming(i + 1, "msg");
  model.RevealFile(evicted, invalid);
  const auto closed = saved(false);
  model.SetSender({});
  model.RevealFile(closed, invalid);
}

TEST_F(UploadFlow, DisconnectWithFullWindow) {
  Start(16 * kUploadChunk);
  tasks_.FastForwardBy(3 * kOneWay);
  ASSERT_EQ(link_.sent, kUploadWindowChunks * kUploadChunk);
  link_.destination.handler->OnMessagePipeClosed();
  link_.source.handler->OnMessagePipeClosed();
  tasks_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(link_.destination.result, "UPLOAD_DISCONNECTED");
  EXPECT_EQ(link_.source.result, "UPLOAD_DISCONNECTED");
  VerifyClean();
}

// A separate ordered channel echoes both text and receipts on the next turn.
class ChatLoop final : public UploadPipe {
 public:
  void Inject(const ChatPacket& packet) {
    Deliver(handler_, packet.SerializeAsString());
  }
  void Start(EventHandler* handler) override {
    handler_ = handler;
    handler_->OnMessagePipeOpen();
  }
  void Send(google::protobuf::MessageLite* message,
            base::OnceClosure done) override {
    auto& packet = *static_cast<ChatPacket*>(message);
    if (!packet.has_diagnostics()) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&ChatLoop::Echo, weak_.GetWeakPtr(),
                                    packet.SerializeAsString()));
    }
    if (done) {
      std::move(done).Run();
    }
  }

 private:
  void Echo(std::string bytes) { Deliver(handler_, bytes); }
  raw_ptr<EventHandler> handler_ = nullptr;
  base::WeakPtrFactory<ChatLoop> weak_{this};
};

TEST_F(UploadFlow, PauseNoticeIsOneWayAndDoesNotConsumeChatIds) {
  ChatPacket notice;
  notice.set_input_paused(true);
  for (bool host : {true, false}) {
    ChatChannel channel(host);
    auto pipe = std::make_unique<ChatLoop>();
    auto* peer = pipe.get();
    channel.Attach(kChatCapability, std::move(pipe));
    peer->Inject(notice);
    EXPECT_EQ(ChatChannel::ViewerPaused(), !host);
    ChatPacket resume;
    resume.set_input_paused(false);
    resume.set_id(1);
    peer->Inject(resume);
    EXPECT_EQ(ChatChannel::ViewerPaused(), !host);
    resume.clear_id();
    peer->Inject(resume);
    EXPECT_FALSE(ChatChannel::ViewerPaused());
    peer->Inject(notice);
    channel.Close();
    EXPECT_FALSE(ChatChannel::ViewerPaused());
  }
}

TEST_F(UploadFlow, StalledTransferLeavesChatAndCancelAvailable) {
  link_.withhold_acks = true;
  Start(16 * kUploadChunk);
  tasks_.FastForwardBy(base::Seconds(2));
  ASSERT_EQ(link_.sent, kUploadWindowChunks * kUploadChunk);
  EXPECT_EQ(link_.source.confirmed, 0u);
  EXPECT_EQ(link_.destination.confirmed, link_.sent);
  ChatChannel chat;
  chat.Attach(kChatCapability, std::make_unique<ChatLoop>());
  ASSERT_TRUE(Conversation::Get().Send("传输中"));
  tasks_.RunUntilIdle();
  Conversation::View view;
  ASSERT_TRUE(Conversation::Get().Read(0, &view));
  ASSERT_GE(view.entries.size(), 2u);
  EXPECT_EQ(view.entries.back().text, "传输中");
  EXPECT_EQ(view.entries.back().kind, Conversation::Kind::kIncoming);
  EXPECT_EQ(view.entries[view.entries.size() - 2].status.id,
            l10n::Id::kDelivered);
  sender_.Cancel();
  tasks_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(link_.source.result, "UPLOAD_CANCELED");
  EXPECT_EQ(link_.destination.result, "UPLOAD_CANCELED");
  VerifyClean();
}

TEST_F(UploadFlow, FileCardShowsConfirmedBytesAndExpiresStaleSpeed) {
  constexpr uint64_t size = 64 * 1024 * 1024;
  auto dialog = MakeConversationDialog(Pick(link_.source));
  dialog->Show(true, {}, 0, base::BindOnce([](base::FilePath) {}),
               base::BindOnce([] {}));
  dialog->Offered("资料.bin", size);
  auto& conversation = Conversation::Get();
  Conversation::View view;
  ASSERT_TRUE(conversation.Read(0, &view));
  ASSERT_TRUE(view.file_id);
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kAwaitingPeer);
  dialog->Progress(0, size);
  tasks_.FastForwardBy(base::Milliseconds(500));
  dialog->Progress(kUploadChunk, size);
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().progress_percent, 0);
  EXPECT_NE(view.entries.back().Body().find("32.0 KiB / 64.0 MiB"),
            std::string::npos);
  tasks_.FastForwardBy(base::Milliseconds(500));
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_NE(view.entries.back().Body().find("32.0 KiB/s"), std::string::npos);
  tasks_.FastForwardBy(base::Seconds(1));
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_NE(view.entries.back().Body().find("0 B/s"), std::string::npos);
  dialog->Progress(size, size);
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_LT(view.entries.back().progress_percent, 100);
  dialog->Saving();
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kWaitingForSave);
  EXPECT_FALSE(view.can_cancel);
  EXPECT_NE(view.file_id, 0u);
  tasks_.FastForwardBy(base::Seconds(2));
  EXPECT_FALSE(conversation.Read(view.revision, &view));
  dialog->Result("UPLOAD_SENT");
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kPeerSaved);
  EXPECT_EQ(view.file_id, 0u);
}

TEST_F(UploadFlow, UnconfirmedIsDistinctFromFailureAndCancel) {
  auto dialog = MakeConversationDialog(Pick(link_.source));
  dialog->Show(true, {}, 0, base::BindOnce([](base::FilePath) {}),
               base::BindOnce([] {}));
  dialog->Offered("sent.bin", 0);
  dialog->Saving();
  dialog->Result("UPLOAD_UNCONFIRMED");
  Conversation::View view;
  ASSERT_TRUE(Conversation::Get().Read(0, &view));
  EXPECT_EQ(view.entries.back().file_phase, Conversation::FilePhase::kUnconfirmed);
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kSaveUnconfirmed);
  EXPECT_FALSE(view.entries.back().can_reveal);
  EXPECT_EQ(view.file_id, 0u);
}

TEST_F(UploadFlow, EmptyFileCardCanFailAtCommit) {
  auto dialog = MakeConversationDialog(Pick(link_.destination));
  dialog->Show(false, "empty.bin", 0, base::BindOnce([](base::FilePath) {}),
               base::BindOnce([] {}));
  auto& conversation = Conversation::Get();
  Conversation::View view;
  ASSERT_TRUE(conversation.Read(0, &view));
  ASSERT_TRUE(view.can_accept);
  conversation.FileAction(view.file_id, true);
  tasks_.RunUntilIdle();
  dialog->Progress(0, 0);
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_LT(view.entries.back().progress_percent, 100);
  dialog->Saving();
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kSavingFile);
  EXPECT_FALSE(view.can_cancel);
  dialog->Result("UPLOAD_ERROR");
  ASSERT_TRUE(conversation.Read(view.revision, &view));
  EXPECT_EQ(view.entries.back().file_phase, Conversation::FilePhase::kFailed);
  EXPECT_EQ(view.entries.back().status.id, l10n::Id::kTransferFailed);
}

}  // namespace
}  // namespace remote_desktop

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  TestTimeouts::Initialize();
  CHECK(remote_desktop::InitializeSessionIcu());
  base::ScopedTempDir dir;
  CHECK(dir.CreateUniqueTempDir());
  CHECK_EQ(setenv("XDG_CONFIG_HOME", dir.GetPath().value().c_str(), 1), 0);
  return RUN_ALL_TESTS();
}
