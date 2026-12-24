#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/shared/conversation.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/task/bind_post_task.h"
#include "base/time/time.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remoting/base/compound_buffer.h"

namespace remote_desktop {
using l10n::Id;
Conversation::View::View() = default;
Conversation::View::~View() = default;
Conversation::View& Conversation::View::operator=(const View&) = default;
Conversation::Conversation() = default;
Conversation::~Conversation() = default;

namespace {
bool ValidText(const std::string& text) {
  return !text.empty() && text.size() <= kMaxChatBytes &&
         base::IsStringUTF8(text) && text.find('\0') == std::string::npos &&
         text.find_first_not_of(" \t\r\n") != std::string::npos;
}
std::string LocalDate(const base::Time::Exploded& local) {
  return base::StringPrintf("%04d-%02d-%02d", local.year, local.month,
                            local.day_of_month);
}

}  // namespace

Conversation::Entry::Entry(Kind kind,
                           uint64_t id,
                           std::string text,
                           l10n::Message status,
                           bool sent_file,
                           uint64_t size)
    : kind(kind),
      id(id),
      text(std::move(text)),
      status(std::move(status)),
      size(size),
      sent_file(sent_file) {}
Conversation::Entry::Entry(const Entry&) = default;
Conversation::Entry::Entry(Entry&&) noexcept = default;
Conversation::Entry& Conversation::Entry::operator=(const Entry&) = default;
Conversation::Entry& Conversation::Entry::operator=(Entry&&) noexcept = default;
Conversation::Entry::~Entry() = default;

std::string Conversation::Entry::Body() const {
  if (kind != Kind::kFile) {
    return text;
  }
  std::string label =
      text.empty()
          ? l10n::Tr(Id::kFile)
          : text + "\n" +
                l10n::Message{l10n::ByteCountUnit(size), std::to_string(size)}
                    .Render();
  return label + "\n" + status.Render();
}
std::string Conversation::Entry::Caption() const {
  return kind == Kind::kOutgoing ? time + " · " + status.Render() : time;
}

std::string Conversation::View::DateLabel(const Entry& entry) const {
  return entry.date == today ? l10n::Tr(Id::kToday) : entry.date;
}

Conversation& Conversation::Get() {
  static base::NoDestructor<Conversation> instance;
  return *instance;
}
bool Conversation::Read(uint64_t revision,
                        View* view,
                        std::optional<l10n::Language> previous_language) {
  l10n::RefreshLanguage();
  const auto language = l10n::EffectiveLanguage();
  base::AutoLock guard(lock_);
  if (view_.revision == revision &&
      (!previous_language || *previous_language == language)) {
    return false;
  }
  *view = view_;
  view->language = language;
  base::Time::Exploded local;
  base::Time::Now().LocalExplode(&local);
  view->today = LocalDate(local);
  return true;
}
bool Conversation::online() {
  base::AutoLock guard(lock_);
  return view_.online;
}
void Conversation::Append(Entry entry) {
  if (view_.entries.size() >= 128) {
    auto it = std::find_if(
        view_.entries.begin(), view_.entries.end(), [&](const Entry& row) {
          return row.kind != Kind::kFile || row.id != view_.file_id;
        });
    view_.entries.erase(it);
  }
  base::Time::Exploded local;
  base::Time::Now().LocalExplode(&local);
  entry.time = base::StringPrintf("%02d:%02d", local.hour, local.minute);
  entry.date = LocalDate(local);
  entry.sequence = view_.revision + 1;
  view_.entries.push_back(std::move(entry));
  ++view_.revision;
}
Conversation::Entry* Conversation::Find(Kind kind, uint64_t id) {
  for (auto it = view_.entries.rbegin(); it != view_.entries.rend(); ++it) {
    if (it->kind == kind && it->id == id) {
      return &*it;
    }
  }
  return nullptr;
}
void Conversation::SetSender(
    base::RepeatingCallback<void(std::string)> sender) {
  base::AutoLock guard(lock_);
  sender_ = std::move(sender);
  view_.online = !!sender_;
  if (sender_) {
    next_message_ = 0;
  } else {
    for (auto& row : view_.entries) {
      if (row.kind == Kind::kOutgoing && row.status.id == Id::kSending) {
        row.status = Id::kUnconfirmed;
      }
    }
  }
  ++view_.revision;
}
bool Conversation::Send(std::string text) {
  if (!ValidText(text)) {
    return false;
  }
  base::RepeatingCallback<void(std::string)> sender;
  {
    base::AutoLock guard(lock_);
    if (!sender_) {
      return false;
    }
    Append({Kind::kOutgoing, ++next_message_, text, Id::kSending});
    sender = sender_;
  }
  sender.Run(std::move(text));
  return true;
}
void Conversation::Incoming(uint64_t id, std::string text) {
  base::AutoLock guard(lock_);
  ++view_.notices;
  if (prefs::Session()[prefs::kChat]) ++view_.reveals;
  Append({Kind::kIncoming, id, std::move(text), {}});
}
void Conversation::Delivered(uint64_t id) {
  base::AutoLock guard(lock_);
  if (auto* row = Find(Kind::kOutgoing, id)) {
    row->status = Id::kDelivered;
    ++view_.revision;
  }
}
void Conversation::SetFocusHandler(
    base::RepeatingCallback<void(bool)> handler) {
  base::AutoLock guard(lock_);
  focus_ = std::move(handler);
}
void Conversation::SetEditing(bool editing) {
  base::RepeatingCallback<void(bool)> focus;
  {
    base::AutoLock guard(lock_);
    focus = focus_;
  }
  if (focus) {
    focus.Run(editing);
  }
}
uint64_t Conversation::StartFile(bool sender,
                                 std::string name,
                                 uint64_t size,
                                 base::RepeatingClosure accept,
                                 base::RepeatingClosure cancel) {
  base::AutoLock guard(lock_);
  view_.file_id = ++next_file_;
  accept_ = std::move(accept);
  cancel_ = std::move(cancel);
  view_.can_accept = !!accept_;
  view_.can_cancel = !!cancel_;
  if (!sender) {
    ++view_.notices;
    ++view_.reveals;
  }
  Append({Kind::kFile, view_.file_id, std::move(name),
          sender ? Id::kChoosingFile : Id::kAwaitingAcceptance, sender, size});
  return view_.file_id;
}
void Conversation::FileStatus(uint64_t id,
                              l10n::Message status,
                              FilePhase phase,
                              int progress_percent) {
  const bool finished = phase == FilePhase::kSaved ||
                        phase == FilePhase::kCanceled ||
                        phase == FilePhase::kFailed;
  base::AutoLock guard(lock_);
  if (id != view_.file_id || !id) {
    return;
  }
  auto* row = Find(Kind::kFile, id);
  if (finished) {
    view_.file_id = 0;
    view_.can_accept = view_.can_cancel = false;
    accept_.Reset();
    cancel_.Reset();
  }
  if (row && (row->file_phase != phase || row->status != status ||
              row->progress_percent != progress_percent)) {
    row->progress_percent = progress_percent;
    row->file_phase = phase;
    row->status = std::move(status);
    ++view_.revision;
  }
}
void Conversation::FileName(uint64_t id, std::string name, uint64_t size) {
  base::AutoLock guard(lock_);
  if (!id || id != view_.file_id) {
    return;
  }
  if (auto* row = Find(Kind::kFile, id)) {
    row->text = std::move(name);
    row->size = size;
    row->status = Id::kAwaitingPeer;
    ++view_.revision;
  }
}
void Conversation::FileAction(uint64_t id, bool accept) {
  base::RepeatingClosure action;
  {
    base::AutoLock guard(lock_);
    if (!id || id != view_.file_id) {
      return;
    }
    action = accept ? accept_ : cancel_;
    if (!action) {
      return;
    }
    accept_.Reset();
    view_.can_accept = false;
    if (accept) {
      if (auto* row = Find(Kind::kFile, id)) {
        row->status = Id::kChoosingDestination;
      }
    } else {
      cancel_.Reset();
      view_.can_cancel = false;
    }
    ++view_.revision;
  }
  action.Run();
}

ChatChannel::ChatChannel() = default;
ChatChannel::~ChatChannel() {
  Close();
}
void ChatChannel::Close() {
  OnMessagePipeClosed();
  pipe_.reset();
}
void ChatChannel::Attach(
    const std::string& name,
    std::unique_ptr<remoting::protocol::MessagePipe> pipe) {
  if (pipe_ || !pipe || name != kChatCapability) {
    return;
  }
  pipe_ = std::move(pipe);
  pipe_->Start(this);
}
void ChatChannel::OnMessagePipeOpen() {
  open_ = true;
  Conversation::Get().SetSender(base::BindPostTaskToCurrentDefault(
      base::BindRepeating(&ChatChannel::Send, weak_.GetWeakPtr())));
  // Old peers ignore the unknown protobuf field. Send no periodic reports
  // until a peer has answered with a valid versioned report of its own.
  SendDiagnostics();
  diagnostics_timer_.Start(FROM_HERE, base::Seconds(2),
                           base::BindRepeating([](ChatChannel* self) {
                             if (self->peer_diagnostics_) self->SendDiagnostics();
                           }, base::Unretained(this)));
}
void ChatChannel::SendDiagnostics() {
  if (!open_) {
    return;
  }
  ChatPacket packet;
  packet.set_diagnostics(diagnostics::PeerSnapshot());
  pipe_->Send(&packet, {});
}
void ChatChannel::OnMessagePipeClosed() {
  diagnostics_timer_.Stop();
  peer_diagnostics_ = false;
  if (open_) {
    open_ = false;
    Conversation::Get().SetSender({});
    weak_.InvalidateWeakPtrs();
  }
}
void ChatChannel::Send(std::string text) {
  if (!open_) {
    return;
  }
  ChatPacket packet;
  packet.set_id(++sent_);
  packet.set_text(std::move(text));
  pipe_->Send(&packet, {});
}
void ChatChannel::OnMessageReceived(
    std::unique_ptr<remoting::CompoundBuffer> message) {
  if (!open_ || message->total_bytes() > static_cast<int>(kMaxChatBytes + 32)) {
    return;
  }
  ChatPacket packet;
  remoting::CompoundBufferInputStream stream(message.get());
  if (!packet.ParseFromZeroCopyStream(&stream)) {
    return;
  }
  if (packet.has_diagnostics() && !packet.has_id()) {
    peer_diagnostics_ = diagnostics::ImportPeer(packet.diagnostics());
    return;
  }
  if (packet.has_delivered() && !packet.has_id()) {
    if (packet.delivered() && packet.delivered() <= sent_) {
      Conversation::Get().Delivered(packet.delivered());
    }
  } else if (packet.has_text() && packet.id() == received_ + 1 &&
             ValidText(packet.text())) {
    Conversation::Get().Incoming(++received_, packet.text());
    ChatPacket ack;
    ack.set_delivered(received_);
    pipe_->Send(&ack, {});
  }
}

namespace {
class PanelDialog final : public UploadDialog {
 public:
  explicit PanelDialog(
      base::RepeatingCallback<std::unique_ptr<UploadDialog>()> picker)
      : factory_(std::move(picker)) {}
  ~PanelDialog() override { Result("UPLOAD_DISCONNECTED"); }
  void Show(bool sender,
            std::string name,
            uint64_t size,
            Picked picked,
            base::OnceClosure cancel) override {
    sender_ = sender;
    name_ = std::move(name);
    size_ = size;
    picked_ = std::move(picked);
    cancel_ = std::move(cancel);
    auto choose = base::BindPostTaskToCurrentDefault(
        base::BindRepeating(&PanelDialog::Choose, weak_.GetWeakPtr()));
    auto reject = base::BindPostTaskToCurrentDefault(
        base::BindRepeating(&PanelDialog::Cancel, weak_.GetWeakPtr()));
    id_ = Conversation::Get().StartFile(
        sender_, name_, size_, sender_ ? base::RepeatingClosure() : choose,
        reject);
    if (sender_) {
      Choose();
    }
  }
  void Offered(const std::string& name, uint64_t size) override {
    Conversation::Get().FileName(id_, name, size);
  }
  void Progress(uint64_t bytes, uint64_t size) override {
    int percent = size ? static_cast<int>(100.0 * bytes / size) : 100;
    if (percent == last_percent_ && bytes != size) {
      return;
    }
    last_percent_ = percent;
    auto counts = std::to_string(percent) + "%  " + std::to_string(bytes) +
                  " / " + std::to_string(size);
    Conversation::Get().FileStatus(
        id_, {l10n::ByteCountUnit(size), std::move(counts)},
        Conversation::FilePhase::kTransferring, percent);
  }
  void Result(std::string_view status) override {
    if (!id_) {
      return;
    }
    Id text = Id::kTransferFailed;
    if (status == "UPLOAD_SENT") {
      text = Id::kPeerSaved;
    }
    if (status == "UPLOAD_SAVED") {
      text = Id::kSaved;
    }
    if (status == "UPLOAD_CANCELED") {
      text = Id::kTransferCanceled;
    }
    if (status == "UPLOAD_DISCONNECTED") {
      text = Id::kTransferDisconnected;
    }
    using Phase = Conversation::FilePhase;
    const auto phase = (status == "UPLOAD_SENT" || status == "UPLOAD_SAVED")
                           ? Phase::kSaved
                       : status == "UPLOAD_CANCELED" ? Phase::kCanceled
                                                     : Phase::kFailed;
    Conversation::Get().FileStatus(id_, text, phase);
    id_ = 0;
  }

 private:
  void Cancel() {
    if (cancel_) {
      std::move(cancel_).Run();
    }
  }
  void Choose() {
    if (!picked_) {
      return;
    }
    picker_ = factory_.Run();
    picker_->Show(sender_, name_, size_, std::move(picked_),
                  base::BindOnce(&PanelDialog::Cancel, weak_.GetWeakPtr()));
  }
  int last_percent_ = -1;
  bool sender_ = false;
  uint64_t id_ = 0, size_ = 0;
  std::string name_;
  Picked picked_;
  base::OnceClosure cancel_;
  base::RepeatingCallback<std::unique_ptr<UploadDialog>()> factory_;
  std::unique_ptr<UploadDialog> picker_;
  base::WeakPtrFactory<PanelDialog> weak_{this};
};
}  // namespace
std::unique_ptr<UploadDialog> MakeConversationDialog(
    base::RepeatingCallback<std::unique_ptr<UploadDialog>()> picker) {
  return std::make_unique<PanelDialog>(std::move(picker));
}
}  // namespace remote_desktop
