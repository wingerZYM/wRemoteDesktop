#include "remote_desktop/app/settings/editor.h"
#include "remote_desktop/app/linux/launcher.h"

#include <gtk/gtk.h>
#include <signal.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/memory/raw_ptr.h"
#include "base/strings/stringprintf.h"
#include "remote_desktop/app/host_launcher.h"
#include "remote_desktop/app/l10n/gtk_language.h"
#include "remote_desktop/app/linux/launcher_style.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/shared/linux/local_action.h"

namespace remote_desktop {
namespace {
using l10n::Id;
using l10n::Tr;

struct Launcher;
struct Child {
  raw_ptr<Launcher> owner;
  raw_ptr<GSubprocess> process;
  const uint64_t attempt;
  const bool host;
  guint deadline = 0;
  guint force = 0;
  gint64 expires = 0;
  gint64 connected = 0;
};

struct Launcher {
  HostLauncher host;
  ViewerLauncher viewer;
  std::unique_ptr<Child> child;
  bool fixed = false;
  bool host_page = false;
  bool closing = false;
  bool home_after_stop = false;
  bool renew = false;
  bool updating_audio = false;
  bool wayland = false;
  bool local_controls = false;
  Id notice = Id::kEmpty;
  gint64 copied_until = 0;

  GtkWidget* window;
  GtkWidget* state;
  GtkWidget* privacy;
  GtkWidget* banner;
  GtkWidget* offer;
  GtkWidget* generate;
  GtkWidget* entry;
  GtkWidget* connect;
  GtkWidget* viewer_title;
  GtkWidget* viewer_detail;
  GtkWidget* viewer_status;
  GtkWidget* viewer_panel;
  GtkWidget* viewer_clock;
  GtkWidget* host_panel;
  GtkWidget* host_title;
  GtkWidget* host_status;
  GtkWidget* code_row;
  GtkWidget* code;
  GtkWidget* copy;
  GtkWidget* renew_code;
  GtkWidget* back;
  GtkWidget* host_clock;
  GtkWidget* method;
  GtkWidget* audio;
  GtkWidget* chat;
};

void Label(GtkWidget* widget, Id id) {
  gtk_label_set_text(GTK_LABEL(widget), Tr(id));
}

void Button(GtkWidget* widget, Id id) {
  if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), Tr(id)) != 0)
    gtk_button_set_label(GTK_BUTTON(widget), Tr(id));
}

void UpdateTime(Launcher& app) {
  const auto now = g_get_monotonic_time();
  const auto* child = app.child.get();
  if (app.host_page)
    Button(app.copy, app.copied_until > now ? Id::kCopiedCode : Id::kCopyCode);
  const bool countdown = child && child->expires;
  const bool duration = child && child->connected;
  gtk_widget_set_visible(app.host_clock,
                         app.host_page && (countdown || duration));
  gtk_widget_set_visible(app.viewer_clock, !app.host_page && duration);
  if (!countdown && !duration)
    return;
  const auto seconds = static_cast<int>(
      countdown
          ? std::max<gint64>(0, child->expires - now + G_USEC_PER_SEC - 1) /
                G_USEC_PER_SEC
          : (now - child->connected) / G_USEC_PER_SEC);
  const auto time = base::StringPrintf("%02d:%02d", seconds / 60, seconds % 60);
  const auto message = l10n::Message(
      countdown ? Id::kCodeCountdown : Id::kSessionDuration, time);
  gtk_label_set_text(
      GTK_LABEL(app.host_page ? app.host_clock : app.viewer_clock),
      message.Render().c_str());
}

void Render(Launcher& app) {
  const bool host = app.host_page;
  const bool viewing = !host && app.child;
  const bool sharing = host && app.host.connected();
  const bool requested = host && app.host.requested();
  const bool helping = viewing && app.viewer.message().id == Id::kFirstFrame;
  const bool home = !host && !viewing;
  gtk_widget_set_visible(app.offer, home && !app.fixed);
  gtk_widget_set_visible(app.viewer_panel, !host);
  gtk_widget_set_visible(app.host_panel, host);
  gtk_widget_set_visible(app.banner, home && app.notice != Id::kEmpty);
  Label(app.banner, app.notice);
  Label(app.privacy, sharing   ? Id::kSharingPrivacy
                     : viewing ? Id::kHelpingPrivacy
                               : Id::kHomePrivacy);
  Id state = Id::kLocalNotShared;
  if (host) {
    if (sharing)
      state = Id::kSharingNow;
    else if (requested)
      state = app.host.status() == Id::kLocalApproved ? Id::kConnectingPeer
                                                      : Id::kWaitingLocally;
    else if (app.host.copy_enabled())
      state = Id::kWaitingForPeer;
    Label(app.host_title, sharing     ? Id::kSharingThisComputer
                          : requested ? Id::kShareRequested
                                      : Id::kGivePeerCode);
    Label(app.host_status, app.host.status() == Id::kCodeExpires
                               ? Id::kHostWaitingCode
                               : app.host.status());
    const auto display = DisplaySupportCode(app.host.code());
    if (display != gtk_entry_get_text(GTK_ENTRY(app.code)))
      gtk_entry_set_text(GTK_ENTRY(app.code), display.c_str());
    gtk_widget_set_visible(app.code_row, !requested);
    gtk_widget_set_sensitive(app.copy, app.host.copy_enabled());
    gtk_widget_set_visible(app.renew_code, !requested);
    gtk_widget_set_sensitive(app.renew_code,
                             !app.child || app.host.copy_enabled());
    Button(app.renew_code, app.child ? Id::kReplaceCode : Id::kNewCode);
    gtk_widget_set_visible(app.back, !app.fixed || app.child);
    gtk_widget_set_sensitive(app.back, !app.host.stopping());
    Button(app.back, app.child ? Id::kStopAssistance : Id::kReturnHome);
    gtk_widget_set_visible(app.method, !requested);
    gtk_widget_set_visible(app.chat, sharing);
    gtk_widget_set_visible(app.audio, sharing);
    app.updating_audio = true;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.audio),
                                 app.host.shares_audio());
    app.updating_audio = false;
    gtk_widget_set_sensitive(app.audio, app.local_controls &&
                                         app.host.can_change_audio());
    std::string chat = app.host.ChatLabel();
    if (app.host.unread() && app.wayland)
      chat += Tr(Id::kLocalF12);
    gtk_button_set_label(GTK_BUTTON(app.chat), chat.c_str());
    gtk_widget_set_sensitive(app.chat, app.local_controls &&
                                        app.host.unread().has_value());
  } else {
    const auto& message = app.viewer.message();
    if (viewing)
      state = helping                              ? Id::kHelpingNow
              : message.id == Id::kAwaitingConsent ? Id::kRequestSent
                                                   : Id::kConnectingPeer;
    Label(app.viewer_title, helping ? Id::kRemoteActive
                            : viewing && message.id == Id::kAwaitingConsent
                                ? Id::kWaitForApproval
                                : Id::kGiveHelp);
    gtk_widget_set_visible(app.entry, home || app.fixed);
    gtk_widget_set_sensitive(app.entry, app.viewer.input_enabled());
    const bool explain = home && !app.fixed && message.id == Id::kEnterHostCode;
    gtk_widget_set_visible(app.viewer_detail, explain);
    gtk_widget_set_visible(app.viewer_status, !explain);
    gtk_label_set_text(GTK_LABEL(app.viewer_status),
                       message.id == Id::kReadyToConnect ? Tr(Id::kViewerReadySummary)
                                                        : message.Render().c_str());
    Button(app.connect,
           home && !app.fixed ? Id::kConnectPeer : app.viewer.button_label());
    gtk_widget_set_sensitive(app.connect, app.viewer.button_enabled());
  }
  Label(app.state, state);
  UpdateTime(app);
}

void Start(Launcher& app, bool host);

void ArmStopTimer(Child* child) {
  if (child->force)
    return;
  child->force = g_timeout_add_seconds(
      8,
      [](gpointer data) -> gboolean {
        auto* child = static_cast<Child*>(data);
        child->force = 0;
        if (child->host
                ? child->owner->host.should_force_stop(child->attempt)
                : child->owner->viewer.should_force_stop(child->attempt))
          g_subprocess_force_exit(child->process);
        return G_SOURCE_REMOVE;
      },
      child);
}

void Stop(
    Launcher& app,
    HostLauncher::AfterStop after = HostLauncher::AfterStop::kEnd,
    ViewerLauncher::StopReason reason = ViewerLauncher::StopReason::kUser) {
  auto* child = app.child.get();
  if (!child)
    return;
  if (child->host ? !app.host.Stop(after) : !app.viewer.Stop(reason))
    return;
  g_clear_handle_id(&child->deadline, g_source_remove);
  child->expires = 0;
  g_subprocess_send_signal(child->process, SIGTERM);
  ArmStopTimer(child);
  Render(app);
}

// EOF precedes the exit callback. A replacement can only start after both
// the status pipe and the previous process (including its display lease) close.
void Finished(GObject* object, GAsyncResult* result, gpointer data) {
  auto* child = static_cast<Child*>(data);
  auto& app = *child->owner;
  auto* process = G_SUBPROCESS(object);
  const bool ok = g_subprocess_wait_finish(process, result, nullptr) &&
                  g_subprocess_get_successful(process);
  g_clear_handle_id(&child->deadline, g_source_remove);
  g_clear_handle_id(&child->force, g_source_remove);
  if (child->host) {
    const bool home =
        !app.fixed && (app.host.requested() || app.home_after_stop);
    app.host.Finished(child->attempt, ok);
    if (home) {
      app.host_page = false;
      app.notice = app.host.status();
    }
  } else {
    app.viewer.Finished(child->attempt, ok);
  }
  app.child.reset();
  g_object_unref(process);
  if (app.closing) {
    gtk_main_quit();
    return;
  }
  if (app.renew) {
    Start(app, true);
    return;
  }
  Render(app);
  gtk_widget_grab_focus(app.host_page ? app.renew_code : app.entry);
}

void ReadStatus(GObject* object, GAsyncResult* result, gpointer data) {
  auto* child = static_cast<Child*>(data);
  auto& app = *child->owner;
  auto* stream = G_DATA_INPUT_STREAM(object);
  gchar* line =
      g_data_input_stream_read_line_finish(stream, result, nullptr, nullptr);
  if (!line) {
    g_object_unref(stream);
    g_subprocess_wait_async(child->process, nullptr, Finished, child);
    return;
  }
  const bool changed = child->host ? app.host.OnLine(child->attempt, line)
                                   : app.viewer.OnLine(child->attempt, line);
  g_free(line);
  if (changed) {
    // The Viewer can also disconnect from its own desktop window.
    if (!child->host && app.viewer.stopping())
      ArmStopTimer(child);
    if (child->host && app.host.awaiting_claim(child->attempt)) {
      if (!child->expires) {
        child->expires = g_get_monotonic_time() +
                         gint64{kSupportCodeLifetimeSeconds} * G_USEC_PER_SEC;
        child->deadline = g_timeout_add(
            kSupportCodeLifetimeSeconds * 1000,
            [](gpointer data) -> gboolean {
              auto* child = static_cast<Child*>(data);
              child->deadline = 0;
              Stop(*child->owner, HostLauncher::AfterStop::kExpired);
              return G_SOURCE_REMOVE;
            },
            child);
      }
    } else {
      g_clear_handle_id(&child->deadline, g_source_remove);
      child->expires = 0;
    }
    if (!child->connected &&
        (child->host ? app.host.connected() : app.viewer.connected())) {
      child->connected = g_get_monotonic_time();
      if (!child->host)
        gtk_entry_set_text(GTK_ENTRY(app.entry), "");
    }
    Render(app);
  }
  g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                      ReadStatus, child);
}

void Start(Launcher& app, bool host) {
  if (app.child || app.closing)
    return;
  const auto attempt = host ? app.host.Start() : app.viewer.Start();
  if (!attempt)
    return;
  if (host)
    app.viewer.ResetForHosting();
  if (host && !app.host_page)
    gtk_entry_set_text(GTK_ENTRY(app.entry), "");
  app.host_page = host;
  app.home_after_stop = app.renew = false;
  app.copied_until = 0;
  app.notice = Id::kEmpty;
  const std::string option = SessionSignalingArgument();
  std::vector<const gchar*> args{"/proc/self/exe", "--desktop-session",
                                 host ? "--role=host" : "--role=viewer"};
  if (!option.empty())
    args.push_back(option.c_str());
  const auto video_args = SessionVideoArguments(host);
  for (const auto& arg : video_args)
    args.push_back(arg.c_str());
  if (!host && base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
                   "viewer-video-codec") == "h264")
    args.push_back("--viewer-video-codec=h264");
  args.push_back(nullptr);
  const auto flags = static_cast<GSubprocessFlags>(
      G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE);
  auto* process = g_subprocess_newv(args.data(), flags, nullptr);
  if (!process) {
    if (host)
      app.host.LaunchFailed(*attempt);
    else
      app.viewer.LaunchFailed(*attempt);
    Render(app);
    return;
  }
  app.child = std::make_unique<Child>(&app, process, *attempt, host);
  if (!host) {
    app.child->deadline = g_timeout_add(
        ViewerLauncher::kStartupTimeoutSeconds * 1000,
        [](gpointer data) -> gboolean {
          auto* child = static_cast<Child*>(data);
          child->deadline = 0;
          if (child->owner->viewer.awaiting_startup(child->attempt))
            Stop(*child->owner, HostLauncher::AfterStop::kEnd,
                 ViewerLauncher::StopReason::kSessionError);
          return G_SOURCE_REMOVE;
        },
        app.child.get());
    const std::string input =
        std::string(gtk_entry_get_text(GTK_ENTRY(app.entry))) + "\n";
    auto* pipe = g_subprocess_get_stdin_pipe(process);
    if (!g_output_stream_write_all(pipe, input.data(), input.size(), nullptr,
                                   nullptr, nullptr))
      Stop(app, HostLauncher::AfterStop::kEnd,
           ViewerLauncher::StopReason::kSessionError);
    g_output_stream_close(pipe, nullptr, nullptr);
  }
  auto* stream = g_data_input_stream_new(g_subprocess_get_stdout_pipe(process));
  g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, nullptr,
                                      ReadStatus, app.child.get());
  Render(app);
  gtk_widget_grab_focus(host ? app.back : app.connect);
}

// Draw at GTK's logical scale. The color follows the GTK high contrast theme.
gboolean DrawLauncherDevice(GtkWidget* area, cairo_t* cr, gpointer data) {
  const bool host = GPOINTER_TO_INT(data);
  const int width = gtk_widget_get_allocated_width(area);
  const int height = gtk_widget_get_allocated_height(area);
  auto* style = gtk_widget_get_style_context(area);
  gtk_render_background(style, cr, 0, 0, width, height);
  GdkRGBA ink;
  gtk_style_context_get_color(style, gtk_style_context_get_state(style), &ink);
  auto pen = [&](double opacity) {
    cairo_set_source_rgba(cr, ink.red, ink.green, ink.blue, opacity);
  };
  auto line = [&](double x, double y, double x2, double y2, double weight = 2) {
    cairo_set_line_width(cr, weight);
    cairo_move_to(cr, x, y);
    cairo_line_to(cr, x2, y2);
    cairo_stroke(cr);
  };
  auto box = [&](double x, double y, double w, double h) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - 5, y + 5, 5, -G_PI_2, 0);
    cairo_arc(cr, x + w - 5, y + h - 5, 5, 0, G_PI_2);
    cairo_arc(cr, x + 5, y + h - 5, 5, G_PI_2, G_PI);
    cairo_arc(cr, x + 5, y + 5, 5, G_PI, 3 * G_PI_2);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_fill_preserve(cr);
    pen(1);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
  };
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  pen(.12);
  for (int x = 10; x < width; x += 11)
    for (int y = 9; y < height; y += 11)
      line(x, y, x + .1, y, 1.7);
  cairo_translate(cr, width * .5, height * .5);
  const double x = host ? -99 : 14;
  box(x, -24, 76, 44);
  line(x + 38, 20, x + 38, 27);
  line(x + 27, 27, x + 49, 27);
  pen(.4);
  line(x + 11, -12, x + 36, -12, 3);
  line(x + 11, -5, x + 30, -5, 3);
  box(x + 59, -3, 28, 28);
  cairo_set_line_width(cr, 1.7);
  if (host) {
    cairo_move_to(cr, x + 66, 6);
    cairo_line_to(cr, x + 73, 3);
    cairo_line_to(cr, x + 80, 6);
    cairo_curve_to(cr, x + 80, 12, x + 78, 16, x + 73, 19);
    cairo_curve_to(cr, x + 68, 16, x + 66, 12, x + 66, 6);
    cairo_stroke(cr);
    line(x + 70, 10, x + 72, 12);
    line(x + 72, 12, x + 76, 8);
    box(29, -15, 70, 30);
    cairo_arc(cr, 44, -2, 4, 0, 2 * G_PI);
    cairo_stroke(cr);
    line(41, 1, 36, 6);
    line(38, 4, 40, 6);
    for (int i = 0; i < 4; ++i)
      line(60 + i * 8, 0, 60.1 + i * 8, 0, 4);
  } else {
    cairo_move_to(cr, x + 66, 4);
    cairo_line_to(cr, x + 72, 18);
    cairo_line_to(cr, x + 74, 12);
    cairo_line_to(cr, x + 80, 10);
    cairo_close_path(cr);
    cairo_stroke(cr);
    line(x + 74, 12, x + 79, 17);
    box(-90, -17, 55, 33);
    line(-93, 20, -32, 20, 4);
    line(-67, 4, -58, -5);
    line(-65, -5, -58, -5);
    line(-58, -5, -58, 2);
  }
  pen(.7);
  const int start = host ? -15 : -26;
  for (int i = 0; i < 9; ++i)
    line(start + i * 4, 0, start + i * 4 + .1, 0);
  return FALSE;
}

void Chat(Launcher& app) {
  if (!app.child || !app.host.unread())
    return;
  auto* pipe = g_subprocess_get_stdin_pipe(app.child->process);
  if (!g_output_stream_write_all(pipe, &kOpenChatCommand, 1, nullptr, nullptr,
                                 nullptr)) {
    app.host.DisableChat();
    Render(app);
  }
}

void Audio(Launcher& app) {
  if (!app.child || !app.host.can_change_audio())
    return;
  const char command =
      app.host.shares_audio() ? kDisableAudioCommand : kEnableAudioCommand;
  auto* pipe = g_subprocess_get_stdin_pipe(app.child->process);
  if (g_output_stream_write_all(pipe, &command, 1, nullptr, nullptr, nullptr))
    app.host.RequestAudioChange();
  else
    app.host.ReportAudioFailure();
  Render(app);
}

gboolean LocalKey(GtkWidget*, GdkEventKey* event, Launcher* app) {
  if (!app->host_page || !app->host.connected() || !IsWaylandLocalKey(event))
    return FALSE;
  if (gtk_widget_has_focus(app->audio) && app->host.can_change_audio())
    Audio(*app);
  else if (app->host.unread())
    Chat(*app);
  else
    return FALSE;
  return TRUE;
}

void WireActions(Launcher& app) {
  g_signal_connect(
      app.window, "delete-event",
      G_CALLBACK(+[](GtkWidget*, GdkEvent*, Launcher* app) -> gboolean {
        app->closing = true;
        gtk_widget_hide(app->window);
        if (app->child)
          Stop(*app);
        else
          gtk_main_quit();
        return TRUE;
      }),
      &app);
  g_signal_connect(
      app.generate, "clicked",
      G_CALLBACK(+[](GtkButton*, Launcher* app) { Start(*app, true); }), &app);
  g_signal_connect(
      app.entry, "changed", G_CALLBACK(+[](GtkEditable*, Launcher* app) {
        if (app->notice != Id::kSaveUnconfirmed)
          app->notice = Id::kEmpty;
        app->viewer.InputChanged(gtk_entry_get_text(GTK_ENTRY(app->entry)));
        Render(*app);
      }),
      &app);
  g_signal_connect(app.entry, "activate",
                   G_CALLBACK(+[](GtkEntry*, Launcher* app) {
                     if (!app->child && !app->host_page)
                       Start(*app, false);
                   }),
                   &app);
  g_signal_connect(app.connect, "clicked",
                   G_CALLBACK(+[](GtkButton*, Launcher* app) {
                     if (app->child)
                       Stop(*app);
                     else
                       Start(*app, false);
                   }),
                   &app);
  g_signal_connect(app.back, "clicked",
                   G_CALLBACK(+[](GtkButton*, Launcher* app) {
                     if (app->child) {
                       app->home_after_stop = true;
                       Stop(*app);
                     } else if (!app->fixed) {
                       app->host_page = false;
                       Render(*app);
                       gtk_widget_grab_focus(app->entry);
                     }
                   }),
                   &app);
  g_signal_connect(app.renew_code, "clicked",
                   G_CALLBACK(+[](GtkButton*, Launcher* app) {
                     if (!app->child) {
                       Start(*app, true);
                     } else if (app->host.copy_enabled()) {
                       app->renew = true;
                       Stop(*app, HostLauncher::AfterStop::kRenew);
                     }
                   }),
                   &app);
  g_signal_connect(
      app.copy, "clicked", G_CALLBACK(+[](GtkButton*, Launcher* app) {
        if (app->host.copy_enabled()) {
          gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                 app->host.code().c_str(), -1);
          app->copied_until = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
          UpdateTime(*app);
        }
      }),
      &app);
  g_signal_connect(app.chat, "clicked",
                   G_CALLBACK(+[](GtkButton*, Launcher* app) {
                     if (app->wayland) {
                       app->host.ShowLocalChatHint();
                       Render(*app);
                     } else if (IsLocalGtkAction()) {
                       Chat(*app);
                     }
                   }),
                   &app);
  g_signal_connect(app.audio, "toggled",
                   G_CALLBACK(+[](GtkToggleButton*, Launcher* app) {
                     if (app->updating_audio)
                       return;
                     Render(*app);
                     if (app->wayland) {
                       gtk_widget_grab_focus(app->audio);
                       Label(app->host_status, Id::kWaylandAudioConfirm);
                     } else if (IsLocalGtkAction()) {
                       Audio(*app);
                     }
                   }),
                   &app);
  if (app.wayland && app.local_controls)
    g_signal_connect(app.window, "key-release-event", G_CALLBACK(LocalKey),
                     &app);
}

GtkWidget* Pack(GtkWidget* parent,
                GtkWidget* widget,
                const char* style = nullptr,
                bool expand = false) {
  gtk_box_pack_start(GTK_BOX(parent), widget, expand, expand, 0);
  if (style)
    LauncherStyle(widget, style);
  return widget;
}

GtkWidget* Text(GtkWidget* parent, const char* style) {
  auto* label = Pack(parent, gtk_label_new(nullptr), style);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 30);
  return label;
}

GtkWidget* Column(GtkWidget* parent,
                  const char* style,
                  int gap,
                  bool expand = false) {
  return Pack(parent, gtk_box_new(GTK_ORIENTATION_VERTICAL, gap), style,
              expand);
}

GtkWidget* Card(GtkWidget* parent, bool host) {
  auto* card = Column(parent, "wrd-card", 0, true);
  auto* art = Pack(card, gtk_drawing_area_new(),
                   host ? "wrd-host-art" : "wrd-viewer-art");
  gtk_widget_set_size_request(art, -1, 106);
  g_signal_connect(art, "draw", G_CALLBACK(DrawLauncherDevice),
                   GINT_TO_POINTER(host));
  return card;
}

void Build(Launcher& app) {
  app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_default_size(GTK_WINDOW(app.window), app.fixed ? 590 : 800, -1);
  gtk_window_set_resizable(GTK_WINDOW(app.window), FALSE);
  auto* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  auto* body = Column(root, "wrd-body", 14, true);
  app.banner = Text(body, "wrd-banner");
  auto* panels =
      Pack(body, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18), nullptr, true);
  gtk_box_set_homogeneous(GTK_BOX(panels), TRUE);
  app.offer = Card(panels, true);
  auto* left = Column(app.offer, "wrd-content", 9, true);
  auto* title = Text(left, "wrd-title");
  auto* detail = Text(left, "wrd-detail");
  auto* hint = Text(left, "wrd-hint");
  gtk_widget_set_vexpand(hint, TRUE);
  gtk_widget_set_valign(hint, GTK_ALIGN_CENTER);
  app.generate = Pack(left, gtk_button_new(), "wrd-outline");

  app.viewer_panel = Card(panels, false);
  auto* right = Column(app.viewer_panel, "wrd-content", 9, true);
  app.viewer_title = Text(right, "wrd-title");
  app.viewer_detail = Text(right, "wrd-detail");
  app.viewer_status = Text(right, "wrd-detail");
  app.viewer_clock = Text(right, "wrd-clock");
  app.entry = Pack(right, gtk_entry_new(), "wrd-invitation");
  gtk_widget_set_vexpand(app.entry, TRUE);
  gtk_widget_set_valign(app.entry, GTK_ALIGN_CENTER);
  gtk_entry_set_max_length(GTK_ENTRY(app.entry), 512);
  gtk_entry_set_width_chars(GTK_ENTRY(app.entry), 18);
  app.connect = Pack(right, gtk_button_new(), "wrd-primary");

  app.host_panel = Card(panels, true);
  auto* host = Column(app.host_panel, "wrd-content", 12, true);
  app.host_title = Text(host, "wrd-title");
  app.host_status = Text(host, "wrd-detail");
  app.code_row = Pack(host, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12));
  app.code = Pack(app.code_row, gtk_entry_new(), "wrd-code", true);
  gtk_editable_set_editable(GTK_EDITABLE(app.code), FALSE);
  gtk_entry_set_width_chars(GTK_ENTRY(app.code), 14);
  app.copy = Pack(app.code_row, gtk_button_new(), "wrd-primary");
  auto* row = Pack(host, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12));
  app.host_clock = Text(row, "wrd-clock");
  app.chat = Pack(row, gtk_button_new(), "wrd-outline");
  app.audio = Pack(row, gtk_check_button_new());
  auto* actions = Pack(host, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12));
  app.renew_code = Pack(actions, gtk_button_new(), "wrd-outline");
  app.back = gtk_button_new();
  LauncherStyle(app.back, "wrd-stop");
  gtk_box_pack_end(GTK_BOX(actions), app.back, FALSE, FALSE, 0);
  app.method = Pack(host, gtk_expander_new(nullptr));
  auto* method_text = gtk_label_new(nullptr);
  gtk_label_set_xalign(GTK_LABEL(method_text), 0);
  gtk_label_set_line_wrap(GTK_LABEL(method_text), TRUE);
  gtk_container_add(GTK_CONTAINER(app.method), method_text);

  auto* footer =
      Pack(root, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9), "wrd-footer");
  Pack(footer, gtk_image_new_from_icon_name("changes-prevent-symbolic",
                                            GTK_ICON_SIZE_MENU));
  app.privacy = Text(footer, "wrd-privacy");
  gtk_box_set_child_packing(GTK_BOX(footer), app.privacy, TRUE, TRUE, 0, GTK_PACK_START);
  gtk_label_set_max_width_chars(GTK_LABEL(app.privacy), 72);
  app.state = gtk_label_new(nullptr);
  LauncherStyle(app.state, "wrd-state");
  WireActions(app);
  l10n::InstallGtkLauncherMenu(
      GTK_WINDOW(app.window), root,
      [&app, title, detail, hint, method_text] {
        Label(title, Id::kGetHelp);
        Label(detail, Id::kGetHelpDetail);
        Label(hint, Id::kSingleUseHint);
        Button(app.generate, Id::kGenerateCode);
        Label(app.viewer_detail, Id::kGiveHelpDetail);
        gtk_entry_set_placeholder_text(GTK_ENTRY(app.entry),
                                       Tr(Id::kInvitationHint));
        gtk_entry_set_placeholder_text(GTK_ENTRY(app.code), Tr(Id::kCode));
        Button(app.audio, Id::kShareSystemAudio);
        gtk_expander_set_label(GTK_EXPANDER(app.method),
                               Tr(Id::kSharingMethod));
        Label(method_text, app.wayland ? Id::kMethodWayland : Id::kMethodX11);
        Render(app);
      });
  auto* header =
      GTK_HEADER_BAR(gtk_window_get_titlebar(GTK_WINDOW(app.window)));
  gtk_header_bar_set_custom_title(header, app.state);
  gtk_window_set_title(GTK_WINDOW(app.window), "wRemoteDesktop");
  // Only measure the current page when the toplevel is first mapped.
  gtk_widget_show_all(root);
  gtk_widget_show(app.state);
  Render(app);
  gtk_widget_show(app.window);
}
}  // namespace

int RunLinuxLauncher(bool start_host, bool fixed_role) {
  if (!gtk_init_check(nullptr, nullptr))
    return 1;
  Launcher app{};
  app.fixed = fixed_role;
  app.host_page = start_host;
  app.wayland = HostUsesWayland();
  // Never treat XWayland input as a local Wayland authorization.
  app.local_controls =
      app.wayland == !!GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default());
  Build(app);
  prefs::SetActions([&app] {
    prefs::Actions actions;
    if (app.host_page && app.host.connected()) {
      actions.push_back(prefs::FocusAction(Id::kShareSystemAudio,
          app.local_controls && app.host.can_change_audio(), app.host.shares_audio(), [&app] {
            gtk_window_present(GTK_WINDOW(app.window));
            gtk_widget_grab_focus(app.audio);
          }));
    }
    return actions;
  });
  if (start_host)
    Start(app, true);
  else
    gtk_widget_grab_focus(app.fixed ? app.entry : app.generate);
  const guint tick = g_timeout_add(
      500,
      [](gpointer data) -> gboolean {
        UpdateTime(*static_cast<Launcher*>(data));
        return G_SOURCE_CONTINUE;
      },
      &app);
  gtk_main();
  prefs::SetActions({});
  g_source_remove(tick);
  gtk_widget_destroy(app.window);
  return 0;
}
}  // namespace remote_desktop
