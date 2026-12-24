#ifndef REMOTE_DESKTOP_SHARED_UPLOAD_H_
#define REMOTE_DESKTOP_SHARED_UPLOAD_H_

#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/threading/sequence_bound.h"
#include "remote_desktop/shared/upload_dialog.h"
#include "remote_desktop/shared/upload_file.h"
#include "remoting/protocol/message_pipe.h"

namespace remote_desktop {
inline constexpr char kUploadCapability[] = "wrd-file-upload-v1";
inline constexpr char kHostSendCapability[] = "wrd-host-send-v1";
// At most 256 KiB of unacknowledged file payload on the ordered channel.
inline constexpr uint32_t kUploadWindowChunks = 8;
using UploadPipe = remoting::protocol::MessagePipe;

class Upload final : public UploadPipe::EventHandler {
 public:
  using DialogFactory = base::RepeatingCallback<std::unique_ptr<UploadDialog>()>;
  Upload(bool sender, base::RepeatingCallback<void(bool)> pause_input,
         DialogFactory dialogs, base::RepeatingClosure finished = {},
         scoped_refptr<base::SequencedTaskRunner> input_runner = nullptr);
  ~Upload() override;
  void Attach(std::unique_ptr<UploadPipe> pipe);
  bool active() const { return state_ != State::kIdle; }
  void Cancel();

 private:
  enum class State {
    kIdle, kOpen, kOffer, kSelecting, kPreparing, kApproval, kSending,
    kData, kCommit, kReceipt
  };
  void OnMessagePipeOpen() override;
  void OnMessagePipeClosed() override;
  void OnMessageReceived(std::unique_ptr<remoting::CompoundBuffer>) override;
  void SelectFile();
  void ShowPicker();
  void Selected(base::FilePath path);
  void SourceReady(std::optional<uint64_t> size);
  void DestinationReady(bool ready);
  void SendNext();
  void ReadDone(std::optional<std::string> bytes);
  void Wrote(size_t count, bool ok);
  void Committed(bool ok);
  void Credit();
  void Fail(bool canceled = false,
            UploadDialog::Failure failure = UploadDialog::Failure::kNone);
  void Finish(std::string_view status,
              UploadDialog::Failure failure = UploadDialog::Failure::kNone);

  const bool sender_;
  base::RepeatingCallback<void(bool)> pause_input_;
  DialogFactory dialogs_;
  base::RepeatingClosure finished_;
  scoped_refptr<base::SequencedTaskRunner> input_runner_;
  std::unique_ptr<UploadDialog> dialog_;
  std::unique_ptr<UploadPipe> pipe_;
  base::SequenceBound<UploadFile> disk_;
  base::FilePath destination_;
  State state_ = State::kIdle;
  bool input_paused_ = false;
  std::string name_;
  // Both roles advance offset_ only after the destination wrote the data.
  // submitted_ counts bytes already sent or queued on the file sequence.
  uint64_t size_ = 0, offset_ = 0, submitted_ = 0;
  uint32_t window_ = 1, pending_ = 0;
  bool reading_ = false;
  base::WeakPtrFactory<Upload> weak_{this};
};
}  // namespace remote_desktop
#endif
