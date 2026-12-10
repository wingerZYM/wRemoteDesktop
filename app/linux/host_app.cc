#include "remote_desktop/app/linux/host_app.h"
#include "remote_desktop/app/linux/launcher_style.h"

#include <gtk/gtk.h>
#include <signal.h>

#include <memory>
#include <string>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "remote_desktop/app/host_launcher.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/linux/host_platform.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/linux/local_action.h"

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/l10n/gtk_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace remote_desktop {
namespace {
struct HostWindow;

// All callbacks run on the GTK thread. Finished is registered at pipe EOF,
// and removes the stop timer before releasing this child's context.
struct Child {
  raw_ptr<HostWindow> window;
  raw_ptr<GSubprocess> process;
  HostLauncher::Attempt attempt;
  guint expiry_timeout = 0;
  guint stop_timeout = 0;
};

struct HostWindow {
  GtkWidget* window;
  GtkWidget* code;
  GtkWidget* copy;
  GtkWidget* status;
  GtkWidget* action;
  GtkWidget* chat;
  GtkWidget* audio;
  bool rendering_audio = false;
  HostLauncher launcher;
  std::unique_ptr<Child> child;
  bool closing = false;
};

void Render(HostWindow* window) {
  const auto& launcher = window->launcher;
  // Preserve the user's selection when only the language or status changes.
  const std::string display = DisplaySupportCode(launcher.code());
  if (display != gtk_entry_get_text(GTK_ENTRY(window->code)))
    gtk_entry_set_text(GTK_ENTRY(window->code), display.c_str());
  gtk_widget_set_sensitive(window->copy, launcher.copy_enabled());
  gtk_label_set_text(GTK_LABEL(window->status), Tr(launcher.status() == Id::kCodeExpires ? Id::kHostWaitingCode : launcher.status()));
  gtk_button_set_label(GTK_BUTTON(window->action), Tr(launcher.button_label()));
  gtk_widget_set_sensitive(window->action, launcher.button_enabled());

  window->rendering_audio = true;
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(window->audio), launcher.shares_audio());
  window->rendering_audio = false;
  gtk_widget_set_sensitive(window->audio, launcher.can_change_audio());
  const auto& unread = launcher.unread();
  std::string label = launcher.ChatLabel();
  if (unread && IsWaylandHost())
    label += Tr(Id::kLocalF12);
  gtk_button_set_label(GTK_BUTTON(window->chat), label.c_str());
  gtk_widget_set_sensitive(window->chat, unread.has_value());
}

void RequestChat(HostWindow* window) {
  if (!window->child || !window->launcher.unread())
    return;
  auto* pipe = g_subprocess_get_stdin_pipe(window->child->process);
  if (!g_output_stream_write_all(pipe, &kOpenChatCommand, 1, nullptr, nullptr,
                                 nullptr)) {
    window->launcher.DisableChat();
    Render(window);
  }
}

void OpenChat(GtkButton*, HostWindow* window) {
  if (IsWaylandHost()) {
    window->launcher.ShowLocalChatHint();
    Render(window);
  } else if (IsLocalGtkAction()) {
    RequestChat(window);
  }
}

void RequestAudio(HostWindow* window) {
  if (!window->child || !window->launcher.can_change_audio())
    return;
  const char command = window->launcher.shares_audio() ? kDisableAudioCommand : kEnableAudioCommand;
  auto* pipe = g_subprocess_get_stdin_pipe(window->child->process);
  if (g_output_stream_write_all(pipe, &command, 1, nullptr, nullptr, nullptr))
    window->launcher.RequestAudioChange();
  else
    window->launcher.ReportAudioFailure();
  Render(window);
}

void AudioClicked(GtkToggleButton*, HostWindow* window) {
  if (window->rendering_audio)
    return;
  Render(window);
  if (IsWaylandHost()) {
    gtk_widget_grab_focus(window->audio);
    gtk_label_set_text(GTK_LABEL(window->status), Tr(Id::kWaylandAudioConfirm));
  } else if (IsLocalGtkAction()) {
    RequestAudio(window);
  }
}

gboolean LauncherKey(GtkWidget*, GdkEventKey* key, HostWindow* window) {
  if (IsWaylandLocalKey(key) && gtk_widget_has_focus(window->audio) &&
      window->launcher.can_change_audio()) {
    RequestAudio(window);
    return TRUE;
  }
  if (!IsWaylandLocalKey(key) || !window->launcher.unread())
    return FALSE;
  RequestChat(window);
  return TRUE;
}

void Stop(HostWindow* window, HostLauncher::AfterStop after = HostLauncher::AfterStop::kEnd) {
  if (!window->launcher.Stop(after))
    return;
  Render(window);
  auto* child = window->child.get();
  g_clear_handle_id(&child->expiry_timeout, g_source_remove);
  g_subprocess_send_signal(child->process, SIGTERM);
  child->stop_timeout = g_timeout_add_seconds(
      8,
      [](gpointer data) -> gboolean {
        auto* child = static_cast<Child*>(data);
        child->stop_timeout = 0;
        if (child->window->launcher.should_force_stop(child->attempt))
          g_subprocess_force_exit(child->process);
        return G_SOURCE_REMOVE;
      },
      child);
}

void Finished(GObject* object, GAsyncResult* result, gpointer data) {
  auto* child = static_cast<Child*>(data);
  HostWindow* window = child->window;
  auto* session = G_SUBPROCESS(object);
  const bool ok = g_subprocess_wait_finish(session, result, nullptr) &&
                  g_subprocess_get_successful(session);
  g_clear_handle_id(&child->expiry_timeout, g_source_remove);
  if (child->stop_timeout)
    g_source_remove(child->stop_timeout);
  window->launcher.Finished(child->attempt, ok);
  window->child.reset();
  g_object_unref(session);
  if (window->closing)
    gtk_main_quit();
  else
    Render(window);
}

void ReadStatus(GObject* object, GAsyncResult* result, gpointer data) {
  auto* child = static_cast<Child*>(data);
  auto* stream = G_DATA_INPUT_STREAM(object);
  gchar* line = g_data_input_stream_read_line_finish(stream, result, nullptr, nullptr);
  if (!line) {
    g_object_unref(stream);
    g_subprocess_wait_async(child->process, nullptr, Finished, child);
    return;
  }
  if (child->window->launcher.OnLine(child->attempt, line)) {
    if (!child->window->launcher.awaiting_claim(child->attempt)) {
      g_clear_handle_id(&child->expiry_timeout, g_source_remove);
    } else if (!child->expiry_timeout) {
      child->expiry_timeout = g_timeout_add(kSupportCodeLifetimeSeconds * 1000, [](gpointer data) -> gboolean {
        auto* child = static_cast<Child*>(data);
        child->expiry_timeout = 0;
        Stop(child->window, HostLauncher::AfterStop::kExpired);
        return G_SOURCE_REMOVE;
      }, child);
    }
    Render(child->window);
  }
  g_free(line);
  g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                      ReadStatus, child);
}

void StartOrStop(GtkButton*, HostWindow* window) {
  if (window->child) {
    Stop(window);
    return;
  }
  const auto attempt = window->launcher.Start();
  if (!attempt)
    return;
  const std::string option = SessionSignalingArgument();
  const auto flags = static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDIN_PIPE);
  auto* session = g_subprocess_new(flags, nullptr, "/proc/self/exe", "--host-session",
                                   option.empty() ? nullptr : option.c_str(), nullptr);
  if (!session) {
    window->launcher.LaunchFailed(*attempt);
    Render(window);
    return;
  }
  window->child = std::make_unique<Child>(window, session, *attempt);
  Render(window);
  auto* stream = g_data_input_stream_new(g_subprocess_get_stdout_pipe(session));
  g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                      ReadStatus, window->child.get());
}

gboolean Close(GtkWidget*, GdkEvent*, HostWindow* window) {
  window->closing = true;
  gtk_widget_hide(window->window);
  if (window->child) {
    Stop(window);
  } else {
    gtk_main_quit();
  }
  return TRUE;
}
}  // namespace

int RunLinuxHost(int argc, char** argv) {
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  signal(SIGPIPE, SIG_IGN);
  const bool session =
      base::CommandLine::ForCurrentProcess()->HasSwitch("host-session");
  if (session) {
    WatchSessionLauncher();
  }
  if (!OpenLinuxHostDisplay()) {
    Status("NO_DESKTOP");
    g_printerr("%s\n", std::string(Tr(Id::kLinuxDisplayRequired)).c_str());
    return 1;
  }
  if (session) {
    if (!ClaimLinuxHostDisplay()) {
      Status("DISPLAY_BUSY");
      return 1;
    }
    if (StopRequested() || !InitializeSessionIcu()) {
      return 1;
    }
    return RunHost();
  }
  HostWindow window{};
  window.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(window.window), loc::WindowTitle(Id::kHostTitle).c_str());
  gtk_window_set_default_size(GTK_WINDOW(window.window), 482, -1);
  auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
  LauncherStyle(box, "wrd-main");
  auto* layout = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  auto* heading = gtk_label_new(nullptr);
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  auto* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto* code_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto* method = gtk_expander_new(nullptr);
  auto* method_detail = gtk_label_new(nullptr);
  gtk_label_set_xalign(GTK_LABEL(method_detail), 0);
  gtk_label_set_line_wrap(GTK_LABEL(method_detail), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(method_detail), 32);
  gtk_container_add(GTK_CONTAINER(method), method_detail);
  window.code = gtk_entry_new();
  window.copy = gtk_button_new();
  LauncherStyle(heading, "wrd-heading");
  LauncherStyle(window.code, "wrd-code");
  LauncherStyle(window.code, "wrd-readonly");
  gtk_entry_set_width_chars(GTK_ENTRY(window.code), 14);
  LauncherStyle(window.copy, "wrd-primary");
  LauncherStyle(footer, "wrd-footer");
  g_signal_connect(window.copy, "clicked", G_CALLBACK(+[](GtkButton*, HostWindow* w) {
    if (w->launcher.copy_enabled())
      gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                             w->launcher.code().c_str(), -1);
  }), &window);
  gtk_editable_set_editable(GTK_EDITABLE(window.code), FALSE);
  gtk_entry_set_placeholder_text(GTK_ENTRY(window.code), Tr(Id::kCode));
  window.status = gtk_label_new("");
  window.action = gtk_button_new_with_label(Tr(Id::kNewCode));
  window.chat = gtk_button_new();
  auto* options = gtk_expander_new(Tr(Id::kAssistanceOptions));
  window.audio = gtk_check_button_new_with_label(Tr(Id::kShareSystemAudio));
  gtk_container_add(GTK_CONTAINER(options), window.audio);
  g_signal_connect(window.audio, "toggled", G_CALLBACK(AudioClicked), &window);
  LauncherStyle(window.action, "wrd-link");
  LauncherStyle(window.chat, "wrd-link");
  gtk_widget_set_valign(window.chat, GTK_ALIGN_START);
  Render(&window);
  if (IsWaylandHost())
    g_signal_connect(window.window, "key-release-event", G_CALLBACK(LauncherKey), &window);
  g_signal_connect(window.chat, "clicked", G_CALLBACK(OpenChat), &window);
  gtk_box_pack_start(GTK_BOX(top), heading, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(top), window.action, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(code_row), window.code, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(code_row), window.copy, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(footer), method, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(footer), window.chat, FALSE, FALSE, 0);
  for (auto* control : {top, code_row, LauncherStatusRow(window.status), options}) {
    gtk_box_pack_start(GTK_BOX(box), control, FALSE, FALSE, 0);
  }
  gtk_box_pack_start(GTK_BOX(layout), box, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(layout), footer, FALSE, FALSE, 0);
  g_signal_connect(window.action, "clicked", G_CALLBACK(StartOrStop), &window);
  g_signal_connect(window.window, "delete-event", G_CALLBACK(Close), &window);
  loc::InstallGtkLauncherMenu(GTK_WINDOW(window.window), layout, Id::kHostCaption, [&window, heading, method, method_detail, options] {
    gtk_expander_set_label(GTK_EXPANDER(options), Tr(Id::kAssistanceOptions));
    gtk_button_set_label(GTK_BUTTON(window.audio), Tr(Id::kShareSystemAudio));
    gtk_label_set_text(GTK_LABEL(heading), Tr(Id::kHostIntro));
    gtk_label_set_text(GTK_LABEL(method_detail), Tr(IsWaylandHost() ? Id::kMethodWayland : Id::kMethodX11));
    gtk_expander_set_label(GTK_EXPANDER(method), Tr(Id::kSharingMethod));
    gtk_button_set_label(GTK_BUTTON(window.copy), Tr(Id::kCopyCode));
    gtk_window_set_title(GTK_WINDOW(window.window), loc::WindowTitle(Id::kHostTitle).c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(window.code), Tr(Id::kCode));
    Render(&window);
  });
  gtk_widget_show_all(window.window);
  StartOrStop(nullptr, &window);
  gtk_main();
  gtk_widget_destroy(window.window);
  return 0;
}
}  // namespace remote_desktop
