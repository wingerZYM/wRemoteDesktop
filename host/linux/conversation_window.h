#pragma once

#include "base/task/sequenced_task_runner.h"
#include "remote_desktop/shared/linux/conversation_panel.h"
#include "remote_desktop/shared/upload.h"

namespace remote_desktop {

// The launcher forwards local open requests to this session-owned GTK window.
class LinuxConversationWindow {
 public:
  explicit LinuxConversationWindow(scoped_refptr<base::SequencedTaskRunner> network);
  ~LinuxConversationWindow();
  Upload::DialogFactory Dialogs(scoped_refptr<base::SequencedTaskRunner> ui);
  void Poll();

 private:
  GtkConversationPanel panel_;
  GtkWidget* window_;
  bool available_ = false;
  uint64_t unread_ = 0;
};
}  // namespace remote_desktop
