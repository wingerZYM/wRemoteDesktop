#pragma once

#include <gtk/gtk.h>
#include <map>
#include "base/memory/raw_ptr.h"
#include "remote_desktop/shared/conversation.h"

namespace remote_desktop {
class GtkConversationPanel {
 public:
  GtkConversationPanel();
  ~GtkConversationPanel();
  GtkWidget* Create(base::RepeatingClosure send_file, bool host = false);
  void Present();
  bool has_active_file() const { return view_.file_id != 0; }
  void Detach();
  void Refresh(bool can_send_file);
  uint64_t unread() const { return view_.notices - seen_; }

 private:
  struct Row {
    GtkWidget *box, *date, *bubble, *body, *caption, *actions, *progress;
  };
  void RenderHistory(const Conversation::View& next);
  Row NewRow(const Conversation::Entry& entry);
  std::map<uint64_t, Row> rows_;
  bool follow_ = true;
  void PauseWaylandHostInput();
  void Send();
  static gboolean Key(GtkWidget*, GdkEventKey*, GtkConversationPanel*);
  static void Click(GtkButton*, GtkConversationPanel*);
  raw_ptr<GtkWidget> box_ = nullptr;
  raw_ptr<GtkWidget> history_ = nullptr;
  raw_ptr<GtkWidget> edit_ = nullptr;
  raw_ptr<GtkWidget> send_ = nullptr;
  raw_ptr<GtkWidget> file_ = nullptr;
  raw_ptr<GtkWidget> scroll_ = nullptr;
  Conversation::View view_;
  uint64_t seen_ = 0;
  bool host_ = false;
  bool composing_ = false;
  base::RepeatingClosure send_file_;
};
}  // namespace remote_desktop
