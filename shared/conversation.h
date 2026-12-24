#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/synchronization/lock.h"
#include "base/timer/timer.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/upload_dialog.h"
#include "remoting/protocol/message_pipe.h"

namespace remote_desktop {
inline constexpr char kChatCapability[] = "wrd-chat-v1";
inline constexpr size_t kMaxChatBytes = 4096;

// A session subprocess serves one peer. The Windows Host UI reads this model
// on the UI thread while WebRTC and file callbacks update it on their sequence.
class Conversation {
 public:
  Conversation();
  ~Conversation();
  enum class Kind { kIncoming, kOutgoing, kFile };
  enum class FilePhase {
    kPending, kTransferring, kSaving, kSaved, kCanceled, kFailed, kUnconfirmed
  };
  struct Entry {
    Entry(Kind kind,
          uint64_t id,
          std::string text,
          l10n::Message status,
          bool sent_file = false,
          uint64_t size = 0);
    Entry(const Entry&);
    Entry(Entry&&) noexcept;
    Entry& operator=(const Entry&);
    Entry& operator=(Entry&&) noexcept;
    ~Entry();
    Kind kind;
    uint64_t id;
    std::string text;
    l10n::Message status;
    uint64_t size;
    int progress_percent = 0;
    FilePhase file_phase = FilePhase::kPending;
    bool sent_file = false;
    bool can_reveal = false;
    // Unique across message kinds, file transfers and channel restarts.
    uint64_t sequence = 0;
    std::string time;
    std::string date;

    bool outgoing() const { return kind == Kind::kOutgoing || sent_file; }
    std::string Body() const;
    std::string Caption() const;
  };
  struct View {
    View();
    ~View();
    View& operator=(const View&);
    View& operator=(View&&) noexcept = default;
    std::string DateLabel(const Entry& entry) const;
    std::string today;
    l10n::Language language = l10n::Language::kSystem;
    uint64_t revision = 0;
    uint64_t notices = 0;
    uint64_t reveals = 0;
    bool online = false;
    uint64_t file_id = 0;
    bool can_accept = false;
    bool can_cancel = false;
    std::deque<Entry> entries;
  };

  static Conversation& Get();
  bool Read(uint64_t revision,
            View* view,
            std::optional<l10n::Language> previous_language = std::nullopt);
  bool online();
  void SetSender(base::RepeatingCallback<void(std::string)> sender);
  bool Send(std::string text);
  void Incoming(uint64_t id, std::string text);
  void Delivered(uint64_t id);
  void SetFocusHandler(base::RepeatingCallback<void(bool)> handler);
  void SetEditing(bool editing);

  uint64_t StartFile(bool sender,
                     std::string name,
                     uint64_t size,
                     base::RepeatingClosure accept,
                     base::RepeatingClosure cancel);
  void FileProgress(uint64_t id, uint64_t confirmed, uint64_t size,
                    std::optional<uint64_t> bytes_per_second);
  void FileStatus(uint64_t id,
                  l10n::Message status,
                  FilePhase phase,
                  int progress_percent = 0,
                  const base::FilePath& saved_path = {});
  // The UI must verify the local input source before calling this.
  void RevealFile(uint64_t id, bool (*show)(const base::FilePath&));
  void FileName(uint64_t id, std::string name, uint64_t size);
  void FileAction(uint64_t id, bool accept);

 private:
  void Append(Entry entry);
  Entry* Find(Kind kind, uint64_t id);
  base::Lock lock_;
  View view_;
  std::map<uint64_t, base::FilePath> saved_;
  uint64_t next_message_ = 0, next_file_ = 0;
  base::RepeatingCallback<void(std::string)> sender_;
  base::RepeatingClosure accept_, cancel_;
  base::RepeatingCallback<void(bool)> focus_;
};

l10n::Id LocalUploadProblem(UploadDialog::Failure failure,
                            std::string_view status, l10n::Id fallback);

class ChatChannel final : public remoting::protocol::MessagePipe::EventHandler {
 public:
  explicit ChatChannel(bool host = false);
  void SetHostPaused(bool paused);
  static bool ViewerPaused() { return viewer_paused_.load(); }
  ~ChatChannel() override;
  void Close();
  void Attach(const std::string& name,
              std::unique_ptr<remoting::protocol::MessagePipe> pipe);

 private:
  void OnMessagePipeOpen() override;
  void OnMessagePipeClosed() override;
  void OnMessageReceived(
      std::unique_ptr<remoting::CompoundBuffer> message) override;
  void Send(std::string text);
  void SendDiagnostics();
  base::RepeatingTimer diagnostics_timer_;
  const bool host_;
  bool host_paused_ = false;
  static inline std::atomic_bool viewer_paused_{false};
  bool peer_diagnostics_ = false;
  std::unique_ptr<remoting::protocol::MessagePipe> pipe_;
  bool open_ = false;
  uint64_t sent_ = 0, received_ = 0;
  base::WeakPtrFactory<ChatChannel> weak_{this};
};

// The picker is created only after the user chooses a file action in the panel.
std::unique_ptr<UploadDialog> MakeConversationDialog(
    base::RepeatingCallback<std::unique_ptr<UploadDialog>()> picker);
}  // namespace remote_desktop
