#include "remote_desktop/host/session_files.h"

#include <atomic>
#include "base/task/bind_post_task.h"

#include "base/functional/bind.h"
#include "base/threading/sequence_local_storage_slot.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {
namespace {
std::atomic_bool host_send_ready{false};
struct WindowCommands {
  scoped_refptr<base::SequencedTaskRunner> input;
  Upload::DialogFactory dialogs;
  base::WeakPtr<HostSessionFiles> peer;
};

WindowCommands& Commands() {
  static base::SequenceLocalStorageSlot<WindowCommands> slot;
  return slot.GetOrCreateValue();
}
}  // namespace

HostInputPause::HostInputPause(base::RepeatingCallback<void(bool)> apply)
    : apply_(std::move(apply)) {}
HostInputPause::~HostInputPause() = default;
HostChat::HostChat(std::shared_ptr<HostInputPause> inputs)
    : inputs_(std::move(inputs)) {
  Conversation::Get().SetFocusHandler(base::BindPostTaskToCurrentDefault(
      base::BindRepeating(
          [](base::WeakPtr<HostChat> chat, bool editing) {
            if (chat)
              chat->inputs_->Editing(editing);
          },
          weak_.GetWeakPtr())));
}
HostChat::~HostChat() {
  weak_.InvalidateWeakPtrs();
  Conversation::Get().SetFocusHandler({});
  inputs_->Editing(false);
}
void HostChat::Receive(const std::string& name,
                       std::unique_ptr<UploadPipe> pipe) {
  channel_.Attach(name, std::move(pipe));
}

HostSessionFiles::HostSessionFiles(base::RepeatingCallback<void(bool)> pause_input,
                                   OpenChannel open, Upload::DialogFactory dialogs)
    : pause_input_(std::move(pause_input)), open_(std::move(open)),
      dialogs_(std::move(dialogs)) {
  if (open_) {
    Commands().peer = weak_.GetWeakPtr();
    Ready();
  }
}
HostSessionFiles::~HostSessionFiles() {
  host_send_ready = false;
  weak_.InvalidateWeakPtrs();
  if (open_)
    Status("HOST_FILE_OFF");
}
Upload::DialogFactory HostSessionFiles::Dialogs() {
  return Commands().dialogs;
}
void HostSessionFiles::Configure(scoped_refptr<base::SequencedTaskRunner> input,
                                 Upload::DialogFactory dialogs) {
  Commands().dialogs = std::move(dialogs);
  Commands().input = std::move(input);
}
void HostSessionFiles::SendFromHostWindow() {
  auto peer = Commands().peer;
  if (!peer || (peer->transfer_ && peer->transfer_->active()))
    return;
  auto pipe = peer->open_.Run();
  if (!pipe) {
    Status("UPLOAD_ERROR");
    peer->Ready();
    return;
  }
  peer->Start(true, std::move(pipe));
}
void HostSessionFiles::Receive(const std::string& name, std::unique_ptr<UploadPipe> pipe) {
  if (name == kUploadCapability && (!transfer_ || !transfer_->active()))
    Start(false, std::move(pipe));
}
void HostSessionFiles::Start(bool sender, std::unique_ptr<UploadPipe> pipe) {
  host_send_ready = false;
  if (open_)
    Status("HOST_FILE_OFF");
  transfer_ = std::make_unique<Upload>(sender, pause_input_, dialogs_,
      base::BindRepeating(&HostSessionFiles::Ready, weak_.GetWeakPtr()), Commands().input);
  transfer_->Attach(std::move(pipe));
}
void HostSessionFiles::Ready() {
  host_send_ready = !!open_;
  if (open_)
    Status("HOST_FILE_READY");
}
bool HostSessionFiles::CanSendFromHost() {
  return host_send_ready;
}
}  // namespace remote_desktop
