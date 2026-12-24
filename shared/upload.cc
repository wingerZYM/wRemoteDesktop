#include "remote_desktop/shared/upload.h"

#include <algorithm>
#include <limits>
#include <utility>
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/task/thread_pool.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remoting/base/compound_buffer.h"

namespace remote_desktop {
void UploadDialog::Outcome(std::string_view status, Failure failure,
                           const base::FilePath& saved_path) {
  Result(status);
}

using FileMessage = remoting::protocol::FileTransfer;

Upload::Upload(bool sender, base::RepeatingCallback<void(bool)> pause_input,
               DialogFactory dialogs, base::RepeatingClosure finished,
               scoped_refptr<base::SequencedTaskRunner> input_runner)
    : sender_(sender),
      pause_input_(std::move(pause_input)),
      dialogs_(std::move(dialogs)),
      finished_(std::move(finished)),
      input_runner_(std::move(input_runner)) {}
Upload::~Upload() {
  if (active())
    Finish("UPLOAD_DISCONNECTED");
}

void Upload::Attach(std::unique_ptr<UploadPipe> pipe) {
  if (active() || !pipe)
    return;
  name_.clear();
  size_ = offset_ = submitted_ = 0;
  window_ = 1;
  pending_ = 0;
  reading_ = false;
  state_ = State::kOpen;
  pipe_ = std::move(pipe);
  pipe_->Start(this);
}

void Upload::OnMessagePipeOpen() {
  if (state_ != State::kOpen)
    return;
  if (sender_)
    SelectFile();
  else
    state_ = State::kOffer;
}
void Upload::OnMessagePipeClosed() {
  if (active())
    Finish("UPLOAD_DISCONNECTED");
  pipe_.reset();
}
void Upload::SelectFile() {
  state_ = State::kSelecting;
  if (pause_input_) {
    input_paused_ = true;
    pause_input_.Run(true);
    // Let already-queued remote input and the corresponding key/button
    // releases finish on the injector sequence before opening a local picker.
    if (input_runner_) {
      if (!input_runner_->PostTaskAndReply(FROM_HERE, base::DoNothing(),
              base::BindOnce(&Upload::ShowPicker, weak_.GetWeakPtr())))
        Fail();
      return;
    }
  }
  ShowPicker();
}
void Upload::ShowPicker() {
  dialog_ = dialogs_.Run();
  dialog_->Show(sender_, name_, size_,
                base::BindOnce(&Upload::Selected, weak_.GetWeakPtr()),
                base::BindOnce(&Upload::Cancel, weak_.GetWeakPtr()));
}
void Upload::Selected(base::FilePath path) {
  if (state_ != State::kSelecting)
    return;
  if (input_paused_) {
    pause_input_.Run(false);
    input_paused_ = false;
  }
  state_ = State::kPreparing;
  disk_ = base::SequenceBound<UploadFile>(base::ThreadPool::CreateSequencedTaskRunner(
      {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN}));
  if (sender_) {
    name_ = path.BaseName().AsUTF8Unsafe();
    if (!ValidUploadName(name_)) {
      Fail(false, UploadDialog::Failure::kRead);
      return;
    }
    disk_.AsyncCall(&UploadFile::OpenSource).WithArgs(std::move(path))
        .Then(base::BindOnce(&Upload::SourceReady, weak_.GetWeakPtr()));
  } else {
    destination_ = path;
    disk_.AsyncCall(&UploadFile::OpenDestination).WithArgs(std::move(path))
        .Then(base::BindOnce(&Upload::DestinationReady, weak_.GetWeakPtr()));
  }
}
void Upload::SourceReady(std::optional<uint64_t> size) {
  if (!size) {
    Fail(false, UploadDialog::Failure::kRead);
    return;
  }
  size_ = *size;
  dialog_->Offered(name_, size_);
  state_ = State::kApproval;
  UploadPacket packet;
  auto* metadata = packet.mutable_file()->mutable_metadata();
  metadata->set_filename(name_);
  metadata->set_size(size_);
  packet.set_window_chunks(kUploadWindowChunks);
  pipe_->Send(&packet, {});
}
void Upload::DestinationReady(bool ready) {
  if (!ready) {
    Fail(false, UploadDialog::Failure::kSave);
    return;
  }
  state_ = State::kData;
  Credit();
}
void Upload::Credit() {
  dialog_->Progress(offset_, size_);
  UploadPacket packet;
  packet.set_received_bytes(offset_);
  if (!offset_ && window_ > 1)
    packet.set_window_chunks(window_);
  pipe_->Send(&packet, {});
}

void Upload::OnMessageReceived(std::unique_ptr<remoting::CompoundBuffer> buffer) {
  if (!active())
    return;
  UploadPacket packet;
  remoting::CompoundBufferInputStream stream(buffer.get());
  const int packet_size = buffer->total_bytes();
  if (packet_size < 0 || packet_size > static_cast<int>(kUploadChunk + 128) ||
      !packet.ParseFromZeroCopyStream(&stream)) {
    Fail();
    return;
  }
  const auto& msg = packet.file();
  if (msg.has_error()) {
    // End is the commit point. Once the receiver has started publishing the
    // file, its eventual receipt decides the result.
    if (state_ != State::kCommit)
      Finish(msg.error().type() == FileMessage::Error::CANCELED
                 ? "UPLOAD_CANCELED" : "UPLOAD_ERROR");
    return;
  }
  if (packet.has_window_chunks() &&
      (!packet.window_chunks() ||
       (state_ != State::kOffer && state_ != State::kApproval))) {
    Fail();
    return;
  }
  if (packet.has_received_bytes()) {
    const uint64_t ack = packet.received_bytes();
    if (state_ == State::kApproval && ack == 0 &&
        packet.window_chunks() <= kUploadWindowChunks) {
      window_ = packet.window_chunks();
      state_ = State::kSending;
    } else if (state_ == State::kSending && pending_ && ack <= submitted_ &&
               ack == offset_ + std::min<uint64_t>(kUploadChunk, size_ - offset_)) {
      --pending_;
      offset_ = ack;
    } else {
      Fail();
      return;
    }
    dialog_->Progress(offset_, size_);
    SendNext();
    return;
  }
  if (state_ == State::kReceipt && msg.has_success()) {
    Finish("UPLOAD_SENT");
    pipe_.reset();
    return;
  }
  if (state_ == State::kOffer && msg.has_metadata() &&
      msg.metadata().has_size() &&
      msg.metadata().size() <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) &&
      ValidUploadName(msg.metadata().filename())) {
    name_ = msg.metadata().filename();
    size_ = msg.metadata().size();
    window_ = std::min(kUploadWindowChunks, packet.window_chunks());
    SelectFile();
    return;
  }
  if (state_ == State::kData && msg.has_data()) {
    std::string data = std::move(*packet.mutable_file()->mutable_data()->mutable_data());
    const size_t count = data.size();
    if (count && count <= kUploadChunk && count <= size_ - submitted_ &&
        pending_ < window_) {
      // SequenceBound serializes disk writes and their replies. Bound the
      // queue even if the sender ignores the negotiated credit limit.
      submitted_ += count;
      ++pending_;
      disk_.AsyncCall(&UploadFile::Write).WithArgs(std::move(data))
          .Then(base::BindOnce(&Upload::Wrote, weak_.GetWeakPtr(), count));
      return;
    }
  }
  if (state_ == State::kData && msg.has_end() && !pending_ && offset_ == size_) {
    state_ = State::kCommit;
    dialog_->Saving();
    disk_.AsyncCall(&UploadFile::Commit)
        .Then(base::BindOnce(&Upload::Committed, weak_.GetWeakPtr()));
    return;
  }
  Fail();
}
void Upload::SendNext() {
  if (size_ == offset_) {
    state_ = State::kReceipt;
    Status("UPLOAD_WAITING_RECEIPT");
    dialog_->Saving();
    UploadPacket packet;
    packet.mutable_file()->mutable_end();
    pipe_->Send(&packet, {});
    return;
  }
  // An acknowledgement can arrive during the next read. Only one read is
  // outstanding and no data is read past the current receiver window.
  if (reading_ || pending_ == window_ || submitted_ == size_)
    return;
  reading_ = true;
  disk_.AsyncCall(&UploadFile::Read)
      .WithArgs(static_cast<size_t>(std::min<uint64_t>(kUploadChunk, size_ - submitted_)))
      .Then(base::BindOnce(&Upload::ReadDone, weak_.GetWeakPtr()));
}
void Upload::ReadDone(std::optional<std::string> bytes) {
  if (!bytes) {
    Fail(false, UploadDialog::Failure::kRead);
    return;
  }
  reading_ = false;
  ++pending_;
  submitted_ += bytes->size();
  UploadPacket packet;
  packet.mutable_file()->mutable_data()->set_data(std::move(*bytes));
  SendNext();
  pipe_->Send(&packet, {});
}
void Upload::Wrote(size_t count, bool ok) {
  if (!ok) {
    Fail(false, UploadDialog::Failure::kWrite);
    return;
  }
  --pending_;
  offset_ += count;
  Credit();
}
void Upload::Committed(bool ok) {
  if (!ok) {
    Fail(false, UploadDialog::Failure::kSave);
    return;
  }
  UploadPacket packet;
  packet.mutable_file()->mutable_success();
  pipe_->Send(&packet, {});
  Finish("UPLOAD_SAVED");
}
void Upload::Cancel() {
  if (active() && state_ != State::kCommit && state_ != State::kReceipt)
    Fail(true);
}
void Upload::Fail(bool canceled, UploadDialog::Failure failure) {
  if (state_ != State::kOpen) {
    UploadPacket packet;
    packet.mutable_file()->mutable_error()->set_type(
        canceled ? FileMessage::Error::CANCELED : FileMessage::Error::UNEXPECTED_ERROR);
    pipe_->Send(&packet, {});
  }
  Finish(canceled ? "UPLOAD_CANCELED" : "UPLOAD_ERROR", failure);
}
void Upload::Finish(std::string_view status, UploadDialog::Failure failure) {
  if (state_ == State::kReceipt && status == "UPLOAD_DISCONNECTED")
    status = "UPLOAD_UNCONFIRMED";
  weak_.InvalidateWeakPtrs();
  state_ = State::kIdle;
  disk_.Reset();
  if (dialog_) {
    dialog_->Outcome(status, failure,
                     status == "UPLOAD_SAVED" ? destination_ : base::FilePath());
  }
  destination_.clear();
  dialog_.reset();
  if (input_paused_) {
    pause_input_.Run(false);
    input_paused_ = false;
  }
  // Local launcher only. A peer always receives the generic protocol error.
  switch (failure) {
    case UploadDialog::Failure::kRead:
      Status("UPLOAD_READ_FAILED");
      break;
    case UploadDialog::Failure::kWrite:
      Status("UPLOAD_WRITE_FAILED");
      break;
    case UploadDialog::Failure::kSave:
      Status("UPLOAD_SAVE_FAILED");
      break;
    case UploadDialog::Failure::kNone:
      Status(status);
      break;
  }
  if (finished_)
    finished_.Run();
}
}  // namespace remote_desktop
