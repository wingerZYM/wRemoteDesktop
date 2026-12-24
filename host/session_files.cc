#include "remote_desktop/host/session_files.h"

#include <atomic>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "base/threading/sequence_local_storage_slot.h"
#include "remote_desktop/host/manual_control.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/protocol/input_event_tracker.h"
#include "remoting/protocol/input_filter.h"

namespace remote_desktop {
namespace {
std::atomic_bool host_send_ready{false};
struct WindowCommands {
  const void* owner = nullptr;
  std::shared_ptr<HostInputPause> inputs;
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

void HostInputPause::Gate(remoting::protocol::InputEventTracker& tracker,
                          remoting::protocol::InputFilter& filter, bool paused) {
  if (paused)
    tracker.ReleaseAll();
  filter.set_enabled(!paused);
}

void HostInputPause::Install(const void* owner,
                             base::RepeatingCallback<void(bool)> apply) {
  auto& commands = Commands();
  commands.owner = owner;
  commands.inputs = std::make_shared<HostInputPause>(std::move(apply));
  ManualControl::Get().Bind(base::BindPostTaskToCurrentDefault(
      base::BindRepeating(&HostInputPause::Manual,
                          commands.inputs->weak_.GetWeakPtr())));
}

void HostInputPause::Uninstall(const void* owner) {
  auto& commands = Commands();
  if (commands.owner != owner)
    return;
  ManualControl::Get().Bind({});
  commands.inputs->weak_.InvalidateWeakPtrs();
  commands.inputs.reset();
  commands.owner = nullptr;
}

std::shared_ptr<HostInputPause> HostInputPause::Current() {
  return Commands().inputs;
}

void HostInputPause::Apply() {
  // Chromium's continue prompt separately gates the upstream input filter.
  const bool paused = manual_ || editing_ || file_;
  if (applied_ != paused) {
    applied_ = paused;
    apply_.Run(paused);
  }
}

void HostInputPause::Manual(bool paused) {
  manual_ = paused;
  Apply();
  if (notify_)
    notify_.Run(manual_);
}

void HostInputPause::Notify(base::RepeatingCallback<void(bool)> notify) {
  notify_ = std::move(notify);
  if (notify_)
    notify_.Run(manual_);
}

HostChat::HostChat(std::shared_ptr<HostInputPause> inputs)
    : inputs_(std::move(inputs)) {
  inputs_->Notify(base::BindRepeating(
      [](base::WeakPtr<HostChat> chat, bool paused) {
        if (chat)
          chat->channel_.SetHostPaused(paused);
      }, weak_.GetWeakPtr()));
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
  inputs_->Notify({});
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
