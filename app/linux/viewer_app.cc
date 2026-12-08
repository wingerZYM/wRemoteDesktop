#include "remote_desktop/app/linux/viewer_app.h"
#include "remote_desktop/app/linux/launcher_style.h"

#include <gtk/gtk.h>
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/linux_util.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/memory/raw_ptr.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/viewer/viewer.h"

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/l10n/gtk_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace remote_desktop {
namespace {
struct App;

// The stream reader, exit callback and stop timer run on the GTK main thread.
// The exit callback is registered at EOF and removes the timer before freeing
// this context. Each callback therefore keeps the identity of its own child.
struct Child {
  raw_ptr<App> app;
  raw_ptr<GSubprocess> process;
  const ViewerLauncher::Attempt attempt;
  guint startup_timeout = 0;
  guint stop_timeout = 0;
};

struct App {
  raw_ptr<GtkWidget> window;
  raw_ptr<GtkWidget> entry;
  raw_ptr<GtkWidget> button;
  raw_ptr<GtkWidget> label;
  ViewerLauncher launcher;
  std::unique_ptr<Child> child;
  bool closing = false;
};

void Render(App* app) {
  const auto& launcher = app->launcher;
  gtk_button_set_label(GTK_BUTTON(app->button.get()),
                       Tr(launcher.button_label()));
  gtk_widget_set_sensitive(app->button, launcher.button_enabled());
  gtk_widget_set_sensitive(app->entry, launcher.input_enabled());
  gtk_label_set_text(GTK_LABEL(app->label.get()),
                     launcher.message().id == Id::kReadyToConnect ? Tr(Id::kViewerReadySummary)
                                                                : launcher.message().Render().c_str());
}

void Validate(GtkEditable*, App* app) {
  app->launcher.InputChanged(gtk_entry_get_text(GTK_ENTRY(app->entry.get())));
  Render(app);
}

void Finished(GObject* object, GAsyncResult* result, gpointer data) {
  auto* child = static_cast<Child*>(data);
  App* app = child->app;
  auto* process = G_SUBPROCESS(object);
  const bool success = g_subprocess_wait_finish(process, result, nullptr) &&
                       g_subprocess_get_successful(process);
  g_clear_handle_id(&child->startup_timeout, g_source_remove);
  if (child->stop_timeout)
    g_source_remove(child->stop_timeout);
  app->launcher.Finished(child->attempt, success);
  app->child.reset();
  g_object_unref(process);
  if (app->closing)
    gtk_main_quit();
  else
    Render(app);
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
  if (child->app->launcher.OnLine(child->attempt, line)) {
    g_clear_handle_id(&child->startup_timeout, g_source_remove);
    if (child->app->launcher.connected())
      gtk_entry_set_text(GTK_ENTRY(child->app->entry.get()), "");
    Render(child->app);
  }
  g_free(line);
  g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr, ReadStatus, child);
}

void Stop(App* app, ViewerLauncher::StopReason reason = ViewerLauncher::StopReason::kUser) {
  if (!app->launcher.Stop(reason))
    return;
  Render(app);
  auto* child = app->child.get();
  g_clear_handle_id(&child->startup_timeout, g_source_remove);
  g_subprocess_send_signal(child->process, SIGTERM);
  child->stop_timeout = g_timeout_add_seconds(8, [](gpointer data) -> gboolean {
    auto* child = static_cast<Child*>(data);
    child->stop_timeout = 0;
    if (child->app->launcher.should_force_stop(child->attempt))
      g_subprocess_force_exit(child->process);
    return G_SOURCE_REMOVE;
  }, child);
}

void Connect(GtkButton*, App* app) {
  if (app->child) {
    Stop(app);
    return;
  }
  const auto attempt = app->launcher.Start();
  if (!attempt)
    return;
  const auto flags = static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDOUT_PIPE);
  const auto* command = base::CommandLine::ForCurrentProcess();
  const std::string option = SessionSignalingArgument();
  std::vector<const gchar*> args{"/proc/self/exe", "--viewer-session"};
  if (!option.empty())
    args.push_back(option.c_str());
  if (command->GetSwitchValueASCII("viewer-video-codec") == "h264")
    args.push_back("--viewer-video-codec=h264");
  args.push_back(nullptr);
  auto* process = g_subprocess_newv(args.data(), flags, nullptr);
  if (!process) {
    app->launcher.LaunchFailed(*attempt);
    Render(app);
    return;
  }
  app->child = std::make_unique<Child>(app, process, *attempt);
  app->child->startup_timeout = g_timeout_add(ViewerLauncher::kStartupTimeoutSeconds * 1000,
      [](gpointer data) -> gboolean {
        auto* child = static_cast<Child*>(data);
        child->startup_timeout = 0;
        if (child->app->launcher.awaiting_startup(child->attempt))
          Stop(child->app, ViewerLauncher::StopReason::kSessionError);
        return G_SOURCE_REMOVE;
      }, app->child.get());
  Render(app);
  std::string input = std::string(gtk_entry_get_text(GTK_ENTRY(app->entry.get()))) + "\n";
  auto* pipe = g_subprocess_get_stdin_pipe(process);
  g_output_stream_write_all(pipe, input.data(), input.size(), nullptr, nullptr, nullptr);
  g_output_stream_close(pipe, nullptr, nullptr);
  auto* stream = g_data_input_stream_new(g_subprocess_get_stdout_pipe(process));
  g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                      ReadStatus, app->child.get());
}

gboolean Close(GtkWidget*, GdkEvent*, App* app) {
  if (app->child) {
    if (app->closing) return TRUE;
    app->closing = true;
    gtk_widget_hide(app->window);
    Stop(app);
  } else {
    gtk_main_quit();
  }
  return TRUE;
}
}  // namespace

int RunLinuxViewer(int argc, char** argv) {
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  const auto* args = base::CommandLine::ForCurrentProcess();
  if (args->HasSwitch("viewer-session") || args->HasSwitch("first-frame")) {
    if (args->HasSwitch("viewer-session")) {
      const pid_t parent = getppid();
      if (parent == 1 || prctl(PR_SET_PDEATHSIG, SIGTERM) < 0 || getppid() != parent)
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    logging::LoggingSettings logs;
    logs.logging_dest = logging::LOG_NONE;
    logging::InitLogging(logs);
    base::GetLinuxDistro();
    if (!remote_desktop::InitializeSessionIcu())
      return 2;
    std::string invitation;
    for (int c; invitation.size() <= 512 && (c = std::getchar()) != EOF && c != '\n';)
      invitation.push_back(static_cast<char>(c));
    return RunViewer(std::move(invitation));
  }
  gtk_init(&argc, &argv);
  App app{};
  app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(app.window.get()), loc::WindowTitle(Id::kViewerTitle).c_str());
  gtk_window_set_default_size(GTK_WINDOW(app.window.get()), 482, -1);
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  LauncherStyle(box, "wrd-main");
  app.entry = gtk_entry_new();
  gtk_entry_set_max_length(GTK_ENTRY(app.entry.get()), 512);
  gtk_entry_set_placeholder_text(GTK_ENTRY(app.entry.get()), Tr(Id::kCodePlaceholder));
  app.button = gtk_button_new_with_label(Tr(Id::kConnect));
  app.label = gtk_label_new("");
  auto* heading = gtk_label_new(nullptr);
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_pack_start(GTK_BOX(row), app.entry, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(row), app.button, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), heading, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), LauncherStatusRow(app.label), FALSE, FALSE, 0);
  LauncherStyle(heading, "wrd-heading");
  LauncherStyle(app.entry, "wrd-code");
  gtk_entry_set_width_chars(GTK_ENTRY(app.entry.get()), 14);
  LauncherStyle(app.button, "wrd-primary");
  gtk_widget_set_can_default(app.button, TRUE);
  gtk_window_set_default(GTK_WINDOW(app.window.get()), app.button);
  gtk_entry_set_activates_default(GTK_ENTRY(app.entry.get()), TRUE);
  g_signal_connect(app.entry.get(), "changed", G_CALLBACK(Validate), &app);
  g_signal_connect(app.button.get(), "clicked", G_CALLBACK(Connect), &app);
  g_signal_connect(app.window.get(), "delete-event", G_CALLBACK(Close), &app);
  loc::InstallGtkLauncherMenu(GTK_WINDOW(app.window.get()), box, Id::kViewerCaption, [&app, heading] {
    gtk_label_set_text(GTK_LABEL(heading), Tr(Id::kViewerIntro));
    gtk_window_set_title(GTK_WINDOW(app.window.get()), loc::WindowTitle(Id::kViewerTitle).c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.entry.get()), Tr(Id::kCodePlaceholder));
    Render(&app);
  });
  Validate(nullptr, &app);
  gtk_widget_show_all(app.window);
  gtk_main();
  app.entry = nullptr;
  app.button = nullptr;
  app.label = nullptr;
  gtk_widget_destroy(app.window.ExtractAsDangling());
  return 0;
}
}  // namespace remote_desktop
