#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/host/linux/conversation_window.h"

#include "remote_desktop/app/l10n/gtk_language.h"

#include <poll.h>
#include <unistd.h>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/system_audio.h"
#include "remote_desktop/host/linux/host_platform.h"
#include "remote_desktop/shared/linux/assist_icon.h"
#include "remote_desktop/shared/linux/local_action.h"
#include "remote_desktop/host/session_files.h"
#include "remote_desktop/shared/linux/upload_dialog.h"
#include "remote_desktop/shared/runtime.h"

using remote_desktop::l10n::Id;
namespace remote_desktop {
LinuxConversationWindow::LinuxConversationWindow(
    scoped_refptr<base::SequencedTaskRunner> network)
    : window_(gtk_window_new(GTK_WINDOW_TOPLEVEL)) {
  SetAssistWindowIcon(GTK_WINDOW(window_));
  auto set_title = [this] {
    gtk_window_set_title(
        GTK_WINDOW(window_),
        l10n::Tr(IsWaylandHost() ? Id::kWaylandChatTitle : Id::kChat));
  };
  set_title();
  l10n::WatchGtkLanguage(window_, set_title);
  gtk_window_set_default_size(GTK_WINDOW(window_), 420, 380);
  auto* box = panel_.Create(base::BindPostTask(std::move(network),
      base::BindRepeating(&HostSessionFiles::SendFromHostWindow)), /*host=*/true);
  gtk_container_add(GTK_CONTAINER(window_), box);
  gtk_widget_show(box);
  g_signal_connect(window_, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), nullptr);
  if (IsWaylandHost()) {
    g_signal_connect(window_, "hide", G_CALLBACK(+[](GtkWidget*, gpointer) {
      wayland_panel_open.store(false);
      Conversation::Get().SetEditing(false);
    }), nullptr);
  } else {
    g_signal_connect(window_, "notify::is-active", G_CALLBACK(+[](
      GtkWindow* window, GParamSpec*, gpointer) {
    Conversation::Get().SetEditing(gtk_window_is_active(window));
  }), nullptr);
  }
}

LinuxConversationWindow::~LinuxConversationWindow() {
  panel_.Detach();
  gtk_widget_destroy(window_);
}

Upload::DialogFactory LinuxConversationWindow::Dialogs(
    scoped_refptr<base::SequencedTaskRunner> ui) {
  return base::BindRepeating(&MakeGtkHostUploadDialog, std::move(ui),
                             base::Unretained(GTK_WINDOW(window_)));
}

void LinuxConversationWindow::Poll() {
  const bool can_send = HostSessionFiles::CanSendFromHost();
  panel_.Refresh(can_send);
  const bool available = Conversation::Get().online() || can_send || panel_.has_active_file();
  const uint64_t unread = panel_.unread();
  if (available != available_ || unread != unread_) {
    available_ = available;
    unread_ = unread;
    Status(available ? "CHAT_READY " + std::to_string(unread) : "CHAT_OFF");
    if (!available)
      gtk_widget_hide(window_);
  }
  pollfd input{STDIN_FILENO, POLLIN, 0};
  char command;
  if (poll(&input, 1, 0) > 0 && (input.revents & POLLIN) &&
      read(STDIN_FILENO, &command, 1) == 1) {
    if (command == kEnableAudioCommand || command == kDisableAudioCommand)
      SetHostAudioEnabled(command == kEnableAudioCommand);
    else if (command == kOpenChatCommand && available)
      panel_.Present();
  }
}
}  // namespace remote_desktop
