#pragma once

#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "remote_desktop/shared/upload.h"
#include "remote_desktop/shared/conversation.h"

namespace remote_desktop {

class HostInputPause {
 public:
  explicit HostInputPause(base::RepeatingCallback<void(bool)> apply);
  ~HostInputPause();
  void File(bool paused) {
    file_ = paused;
    apply_.Run(file_ || editing_);
  }
  void Editing(bool paused) {
    editing_ = paused;
    apply_.Run(file_ || editing_);
  }

 private:
  base::RepeatingCallback<void(bool)> apply_;
  bool file_ = false, editing_ = false;
};

class HostChat {
 public:
  explicit HostChat(std::shared_ptr<HostInputPause> inputs);
  ~HostChat();
  void Receive(const std::string& name, std::unique_ptr<UploadPipe> pipe);

 private:
  std::shared_ptr<HostInputPause> inputs_;
  ChatChannel channel_;
  base::WeakPtrFactory<HostChat> weak_{this};
};

// One owner per authenticated peer, on the remoting network sequence.
class HostSessionFiles {
 public:
  using OpenChannel = base::RepeatingCallback<std::unique_ptr<UploadPipe>()>;
  HostSessionFiles(base::RepeatingCallback<void(bool)> pause_input,
                   OpenChannel open, Upload::DialogFactory dialogs);
  ~HostSessionFiles();
  void Receive(const std::string& name, std::unique_ptr<UploadPipe> pipe);
  static void Configure(scoped_refptr<base::SequencedTaskRunner> input,
                        Upload::DialogFactory dialogs);
  static Upload::DialogFactory Dialogs();
  static void SendFromHostWindow();
  static bool CanSendFromHost();

 private:
  void Start(bool sender, std::unique_ptr<UploadPipe> pipe);
  void Ready();
  base::RepeatingCallback<void(bool)> pause_input_;
  OpenChannel open_;
  Upload::DialogFactory dialogs_;
  std::unique_ptr<Upload> transfer_;
  base::WeakPtrFactory<HostSessionFiles> weak_{this};
};

}  // namespace remote_desktop
