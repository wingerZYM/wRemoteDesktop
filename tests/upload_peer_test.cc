#include "remote_desktop/shared/diagnostics.h"
// A single native endpoint. The driver pairs this executable with the other
// OS's build. Only the ordered MessagePipe and local file choices are faked.
#include <cstdio>
#include <clocale>
#include <memory>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/numerics/safe_conversions.h"
#include "base/memory/raw_ref.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/shared/conversation.h"
#if BUILDFLAG(IS_MAC)
#include "remote_desktop/host/session_files.h"  // nogncheck: Mac Host peer only
#endif
#include "remote_desktop/shared/upload.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remoting/base/compound_buffer.h"

namespace {
using namespace remote_desktop;

struct Scenario {
  base::FilePath wire, path;
  std::string mode, result;
  bool sender;
  uint64_t progress = 0;
};

class Wire final : public UploadPipe {
 public:
  explicit Wire(Scenario& test) : test_(test) {}
  void Start(EventHandler* handler) override {
    handler_ = handler;
    poll_.Start(FROM_HERE, base::Milliseconds(5), this, &Wire::Read);
    handler_->OnMessagePipeOpen();
  }
  void Send(google::protobuf::MessageLite* message, base::OnceClosure done) override {
    if (test_->mode == "chat-legacy" && static_cast<ChatPacket*>(message)->has_diagnostics()) {
      if (done) std::move(done).Run();
      return;
    }
    if (!test_->mode.starts_with("chat")) {
      const auto& packet = *static_cast<UploadPacket*>(message);
      if (packet.file().has_data() || packet.file().has_end())
        CHECK(base::PathExists(test_->wire.AppendASCII("approved")));
    }
    auto path = Packet(test_->sender, outgoing_++);
    auto tmp = path.AddExtension(FILE_PATH_LITERAL("tmp"));
    CHECK(base::WriteFile(tmp, message->SerializeAsString()) && base::Move(tmp, path));
    if (done) std::move(done).Run();
  }
 private:
  base::FilePath Packet(bool sender, unsigned seq) const {
    return test_->wire.AppendASCII(std::string(sender ? "s" : "r") + std::to_string(seq));
  }
  void Read() {
    if (base::PathExists(test_->wire.AppendASCII("disconnect"))) {
      handler_->OnMessagePipeClosed();
      return;
    }
    auto path = Packet(!test_->sender, incoming_);
    if (!base::PathExists(path)) return;
    std::string bytes;
    CHECK(base::ReadFileToString(path, &bytes));
    ++incoming_;
    auto data = std::make_unique<remoting::CompoundBuffer>();
    data->AppendCopyOf(base::as_byte_span(bytes));
    data->Lock();
    handler_->OnMessageReceived(std::move(data));
  }
  const raw_ref<Scenario> test_;
  raw_ptr<EventHandler> handler_ = nullptr;
  unsigned incoming_ = 0, outgoing_ = 0;
  base::RepeatingTimer poll_;
};

constexpr size_t kBytes = 4 * kUploadChunk + 17;
class Prompt final : public UploadDialog {
 public:
  explicit Prompt(Scenario& test) : test_(test) {}
  void Show(bool sender, std::string name, uint64_t size, Picked picked,
            base::OnceClosure cancel) override {
    cancel_ = std::move(cancel);
    if (sender) {
      std::move(picked).Run(test_->path);
      return;
    }
    CHECK(name == "资料.bin" && size == (test_->mode == "empty" ? 0 : kBytes));
    CHECK(!base::PathExists(test_->path));
    // Hold the save dialog open across multiple transport polls.
    decision_.Start(FROM_HERE, base::Milliseconds(80), base::BindOnce(
        &Prompt::Decide, base::Unretained(this), std::move(picked)));
  }
  void Progress(uint64_t bytes, uint64_t size) override {
    CHECK(bytes >= test_->progress && bytes <= size);
    test_->progress = bytes;
    if (bytes && !test_->sender && test_->mode == "collision" && !base::PathExists(test_->path))
      CHECK(base::WriteFile(test_->path, "keep"));
    if (bytes && !test_->sender && test_->mode == "disconnect")
      CHECK(base::WriteFile(test_->wire.AppendASCII("disconnect"), "closed"));
    if (bytes && cancel_ && test_->mode == (test_->sender ? "cancel-send" : "cancel-receive"))
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE, std::move(cancel_));
  }
  void Result(std::string_view status) override { test_->result = status; }
 private:
  void Decide(Picked picked) {
    if (test_->mode == "reject") {
      std::move(cancel_).Run();
      return;
    }
    CHECK(base::WriteFile(test_->wire.AppendASCII("approved"), "yes"));
    std::move(picked).Run(test_->path);
  }
  const raw_ref<Scenario> test_;
  base::OnceClosure cancel_;
  base::OneShotTimer decision_;
};
void WaitUntil(auto predicate) {
  const auto deadline = base::TimeTicks::Now() + base::Seconds(20);
  while (!predicate()) {
    CHECK_LT(base::TimeTicks::Now(), deadline);
    base::RunLoop loop;
    base::OneShotTimer tick;
    tick.Start(FROM_HERE, base::Milliseconds(10), loop.QuitClosure());
    loop.Run();
  }
}

// Two native processes exchange their real channel messages. No live desktop
// or Host consent path is involved in this protocol test.
void CheckChat(Scenario& test) {
  diagnostics::Begin(test.sender);
  diagnostics::Observe(test.sender ? "VIDEO_ENCODER codec=AV1 backend=libaom" : "VIDEO_DECODER codec=AV1 backend=dav1d");
  auto wire = std::make_unique<Wire>(test);
#if BUILDFLAG(IS_MAC)
  bool paused = false;
  auto input = std::make_shared<HostInputPause>(
      base::BindRepeating([](bool* state, bool value) { *state = value; }, &paused));
  HostChat host(input);
  host.Receive(kChatCapability, std::move(wire));
  Conversation::Get().SetEditing(true);
  base::RunLoop().RunUntilIdle();
  CHECK(paused);
  Conversation::Get().SetEditing(false);
  base::RunLoop().RunUntilIdle();
  CHECK(!paused);
#else
  ChatChannel viewer;
  viewer.Attach(kChatCapability, std::move(wire));
#endif
  const std::string own = test.sender ? "客户：你好，文件已收到。" : "客服：你好，请查收资料。";
  const std::string other = test.sender ? "客服：你好，请查收资料。" : "客户：你好，文件已收到。";
  CHECK(Conversation::Get().Send(own));
  WaitUntil([&] {
    Conversation::View view;
    Conversation::Get().Read(0, &view);
    bool received = false, delivered = false;
    for (const auto& entry : view.entries) {
      received |= entry.kind == Conversation::Kind::kIncoming && entry.text == other;
      delivered |= entry.kind == Conversation::Kind::kOutgoing && entry.text == own &&
                   entry.status.id == remote_desktop::l10n::Id::kDelivered;
    }
    const auto metrics = diagnostics::Read();
    bool report = metrics.fields.contains(test.sender ? "peer_decoder_backend" : "peer_encoder_backend");
    if (test.mode == "chat-legacy") CHECK(!report);
    return received && delivered && (test.mode == "chat-legacy" || report);
  });
}

#if BUILDFLAG(IS_MAC)
void CheckHostFile(Scenario& test, Upload::DialogFactory picker) {
  // Exercise the actual negotiated Host handlers and conversation offer/receipt.
  auto dialogs = base::BindRepeating(&MakeConversationDialog, std::move(picker));
  HostSessionFiles::Configure(base::SingleThreadTaskRunner::GetCurrentDefault(), dialogs);
  auto open = base::BindRepeating([](Scenario* s) -> std::unique_ptr<UploadPipe> {
    return std::make_unique<Wire>(*s);
  }, &test);
  bool paused = false;
  HostSessionFiles host(base::BindRepeating([](bool* state, bool b) { *state = b; }, &paused),
                        open, HostSessionFiles::Dialogs());
  if (test.sender)
    HostSessionFiles::SendFromHostWindow();
  else
    host.Receive(kUploadCapability, open.Run());
  WaitUntil([&] {
    Conversation::View view;
    Conversation::Get().Read(0, &view);
    if (view.can_accept) {
      CHECK(paused && !test.sender && !base::PathExists(test.path));
      Conversation::Get().FileAction(view.file_id, test.mode != "reject");
    }
    if (!view.file_id && !view.entries.empty()) {
      CHECK(!paused);
      const char* status = test.mode == "reject" ? "已取消" :
                           (test.sender ? "对方已保存" : "已保存");
      CHECK(view.entries.back().status == status);
      if (test.mode == "reject")
        CHECK(!base::PathExists(test.wire.AppendASCII("approved")));
      return true;
    }
    return false;
  });
  CHECK(HostSessionFiles::CanSendFromHost());
}
#endif
}  // namespace

int main(int argc, char** argv) {
  using namespace remote_desktop;
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
#if BUILDFLAG(IS_LINUX)
  // GTK initializes the filename locale in the real Viewer process.
  CHECK(std::setlocale(LC_CTYPE, ""));
#endif
  const auto& args = *base::CommandLine::ForCurrentProcess();
  CHECK(remote_desktop::InitializeSessionIcu());
  base::SingleThreadTaskExecutor tasks;
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("UploadPeer");
  base::ScopedTempDir temp;
  CHECK(temp.CreateUniqueTempDir());
  Scenario test{args.GetSwitchValuePath("wire"),
                temp.GetPath().Append(base::FilePath::FromUTF8Unsafe("资料.bin")),
                args.GetSwitchValueASCII("case"), {}, args.HasSwitch("send")};
  CHECK(test.wire.IsAbsolute() && base::DirectoryExists(test.wire));
#if !BUILDFLAG(IS_MAC)
  CHECK(!args.HasSwitch("host-panel"));
#endif
  if (test.mode.starts_with("chat")) {
    CheckChat(test);
    base::ThreadPoolInstance::Get()->Shutdown();
    return 0;
  }
  std::string bytes(test.mode == "empty" ? 0 : kBytes, '\0');
  for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>(i);
  if (test.sender) CHECK(base::WriteFile(test.path, bytes));
  base::RunLoop loop;
  base::OneShotTimer timeout;
  timeout.Start(FROM_HERE, base::Seconds(20), loop.QuitClosure());
  auto picker = base::BindRepeating(
      [](Scenario* s) -> std::unique_ptr<UploadDialog> { return std::make_unique<Prompt>(*s); },
      &test);
#if BUILDFLAG(IS_MAC)
  if (args.HasSwitch("host-panel")) {
    CHECK(test.mode == "success" || (test.mode == "reject" && !test.sender));
    CheckHostFile(test, picker);
  } else
#endif
  {
    Upload transfer(test.sender, {}, picker, loop.QuitClosure());
    transfer.Attach(std::make_unique<Wire>(test));
    loop.Run();
    CHECK(!transfer.active());
  }
  base::ThreadPoolInstance::Get()->FlushForTesting();
  const bool saved = test.mode == "success" || test.mode == "empty";
  if (saved) {
    if (!args.HasSwitch("host-panel")) {
      CHECK(test.result == (test.sender ? "UPLOAD_SENT" : "UPLOAD_SAVED"));
      CHECK(test.progress == bytes.size());
    }
  } else if (test.mode == "disconnect") {
    CHECK(test.result == "UPLOAD_DISCONNECTED");
  } else if (!args.HasSwitch("host-panel")) {
    CHECK(test.result == (test.mode == "collision" ? "UPLOAD_ERROR" : "UPLOAD_CANCELED"));
  }
  if (!test.sender) {
    if (saved || test.mode == "collision") {
      std::string data;
      CHECK(base::ReadFileToString(test.path, &data));
      CHECK(data == (saved ? bytes : "keep"));
    } else {
      CHECK(!base::PathExists(test.path));
    }
    base::FileEnumerator parts(temp.GetPath(), false, base::FileEnumerator::FILES,
                               FILE_PATH_LITERAL("*.part"));
    CHECK(parts.Next().empty());
  }
  base::ThreadPoolInstance::Get()->Shutdown();
  return 0;
}
