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
  size_ = offset_ = 0;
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
      Fail();
      return;
    }
    disk_.AsyncCall(&UploadFile::OpenSource).WithArgs(std::move(path))
        .Then(base::BindOnce(&Upload::SourceReady, weak_.GetWeakPtr()));
  } else {
    disk_.AsyncCall(&UploadFile::OpenDestination).WithArgs(std::move(path))
        .Then(base::BindOnce(&Upload::DestinationReady, weak_.GetWeakPtr()));
  }
}
void Upload::SourceReady(std::optional<uint64_t> size) {
  if (!size) {
    Fail();
    return;
  }
  size_ = *size;
  dialog_->Offered(name_, size_);
  state_ = State::kApproval;
  UploadPacket packet;
  auto* metadata = packet.mutable_file()->mutable_metadata();
  metadata->set_filename(name_);
  metadata->set_size(size_);
  pipe_->Send(&packet, {});
}
void Upload::DestinationReady(bool ready) {
  if (!ready) {
    Fail();
    return;
  }
  Credit();
}
void Upload::Credit() {
  state_ = State::kData;
  dialog_->Progress(offset_, size_);
  UploadPacket packet;
  packet.set_received_bytes(offset_);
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
  if (packet.has_received_bytes() &&
      (state_ == State::kApproval || state_ == State::kCredit) &&
      packet.received_bytes() == offset_) {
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
    SelectFile();
    return;
  }
  if (state_ == State::kData && msg.has_data()) {
    std::string data = std::move(*packet.mutable_file()->mutable_data()->mutable_data());
    const size_t count = data.size();
    if (count && count <= kUploadChunk && count <= size_ - offset_) {
      state_ = State::kWrite;
      disk_.AsyncCall(&UploadFile::Write).WithArgs(std::move(data))
          .Then(base::BindOnce(&Upload::Wrote, weak_.GetWeakPtr(), count));
      return;
    }
  }
  if (state_ == State::kData && msg.has_end() && offset_ == size_) {
    state_ = State::kCommit;
    disk_.AsyncCall(&UploadFile::Commit)
        .Then(base::BindOnce(&Upload::Committed, weak_.GetWeakPtr()));
    return;
  }
  Fail();
}
void Upload::SendNext() {
  if (size_ == offset_) {
    state_ = State::kReceipt;
    UploadPacket packet;
    packet.mutable_file()->mutable_end();
    pipe_->Send(&packet, {});
    return;
  }
  state_ = State::kRead;
  disk_.AsyncCall(&UploadFile::Read)
      .WithArgs(static_cast<size_t>(std::min<uint64_t>(kUploadChunk, size_ - offset_)))
      .Then(base::BindOnce(&Upload::ReadDone, weak_.GetWeakPtr()));
}
void Upload::ReadDone(std::optional<std::string> bytes) {
  if (!bytes) {
    Fail();
    return;
  }
  state_ = State::kCredit;
  offset_ += bytes->size();
  UploadPacket packet;
  packet.mutable_file()->mutable_data()->set_data(std::move(*bytes));
  pipe_->Send(&packet, {});
}
void Upload::Wrote(size_t count, bool ok) {
  if (!ok) {
    Fail();
    return;
  }
  offset_ += count;
  Credit();
}
void Upload::Committed(bool ok) {
  if (!ok) {
    Fail();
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
void Upload::Fail(bool canceled) {
  if (state_ != State::kOpen) {
    UploadPacket packet;
    packet.mutable_file()->mutable_error()->set_type(
        canceled ? FileMessage::Error::CANCELED : FileMessage::Error::UNEXPECTED_ERROR);
    pipe_->Send(&packet, {});
  }
  Finish(canceled ? "UPLOAD_CANCELED" : "UPLOAD_ERROR");
}
void Upload::Finish(const char* status) {
  weak_.InvalidateWeakPtrs();
  state_ = State::kIdle;
  disk_.Reset();
  if (dialog_)
    dialog_->Result(status);
  dialog_.reset();
  if (input_paused_) {
    pause_input_.Run(false);
    input_paused_ = false;
  }
  Status(status);
  if (finished_)
    finished_.Run();
}
}  // namespace remote_desktop
