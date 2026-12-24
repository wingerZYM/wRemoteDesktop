#include <algorithm>
#include "remote_desktop/host/manual_control.h"
#include "remote_desktop/shared/linux/local_action.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/linux/sharing_ui.h"
#include "remote_desktop/shared/linux/assist_icon.h"

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/l10n/gtk_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace remote_desktop {
namespace {

void RefreshIcon(GtkWidget* image, gpointer requested_size) {
  auto* icon =
      GDK_PIXBUF(g_object_get_data(G_OBJECT(image), "wrd-source-icon"));
  const int scale = gtk_widget_get_scale_factor(image);
  const int pixels = GPOINTER_TO_INT(requested_size) * scale;
  GdkPixbuf* scaled =
      gdk_pixbuf_scale_simple(icon, pixels, pixels, GDK_INTERP_BILINEAR);
  if (!scaled)
    return;
  auto* surface = gdk_cairo_surface_create_from_pixbuf(scaled, scale, nullptr);
  gtk_image_set_from_surface(GTK_IMAGE(image), surface);
  cairo_surface_destroy(surface);
  g_object_unref(scaled);
}

GtkWidget* IconForWindow(GtkWindow* window, int size) {
  auto* image = gtk_image_new();
  GdkPixbuf* icon = CreateAssistIcon();
  if (icon) {
    gtk_window_set_icon(window, icon);
    g_object_set_data_full(G_OBJECT(image), "wrd-source-icon", icon, g_object_unref);
    g_signal_connect(image, "realize", G_CALLBACK(RefreshIcon),
                     GINT_TO_POINTER(size));
    g_signal_connect(
        image, "notify::scale-factor",
        G_CALLBACK(+[](GtkWidget* image, GParamSpec*, gpointer size) {
          RefreshIcon(image, size);
        }),
        GINT_TO_POINTER(size));
    gtk_widget_set_size_request(image, size, size);
  }
  return image;
}

}  // namespace

GtkWidget* CreateSharingPrompt(bool wayland) {
  loc::ReloadLanguageForPrompt();
  auto* dialog = gtk_dialog_new_with_buttons(
      Tr(Id::kRequestTitle), nullptr, GTK_DIALOG_MODAL, Tr(Id::kCancel),
      GTK_RESPONSE_REJECT, Tr(Id::kAllow), GTK_RESPONSE_ACCEPT, nullptr);
  gtk_window_set_resizable(GTK_WINDOW(dialog), FALSE);
  gtk_window_set_keep_above(GTK_WINDOW(dialog), TRUE);

  auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
  gtk_container_set_border_width(GTK_CONTAINER(row), 16);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                     row, TRUE, TRUE, 0);
  auto* icon = IconForWindow(GTK_WINDOW(dialog), 40);
  gtk_widget_set_valign(icon, GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);

  auto* copy = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
  gtk_box_pack_start(GTK_BOX(row), copy, TRUE, TRUE, 0);
  auto* title = gtk_label_new(nullptr);
  auto* heading = g_markup_printf_escaped(
      "<b>%s</b>", std::string(Tr(Id::kRequestQuestion)).c_str());
  gtk_label_set_markup(GTK_LABEL(title), heading);
  g_free(heading);
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_box_pack_start(GTK_BOX(copy), title, FALSE, FALSE, 0);
  auto* detail =
      gtk_label_new(wayland ? Tr(Id::kConsentWayland) : Tr(Id::kConsentDetail));
  gtk_label_set_xalign(GTK_LABEL(detail), 0);
  gtk_label_set_line_wrap(GTK_LABEL(detail), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(detail), 42);
  gtk_box_pack_start(GTK_BOX(copy), detail, FALSE, FALSE, 0);
  auto* interval = gtk_combo_box_text_new();
  for (auto id : {Id::kPrefMinutes15, Id::kPrefMinutes30, Id::kPrefMinutes60,
                  Id::kPrefUnlimited})
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(interval), Tr(id));
  gtk_combo_box_set_active(GTK_COMBO_BOX(interval), prefs::Session()[prefs::kReminder]);
  g_object_set_data(G_OBJECT(dialog), "wrd-reminder", interval);
  auto* row_interval = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_box_pack_start(GTK_BOX(row_interval), gtk_label_new(Tr(Id::kPrefReminder)), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(row_interval), interval, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(copy), row_interval, FALSE, FALSE, 0);
  auto* hint = gtk_label_new(Tr(Id::kConsentReminderNote));
  gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(hint), 42);
  gtk_label_set_xalign(GTK_LABEL(hint), 0);
  gtk_box_pack_start(GTK_BOX(copy), hint, FALSE, FALSE, 0);
  gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT);
  gtk_widget_grab_focus(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT));
  return dialog;
}

void StyleSharingBar(GtkWindow* window, GtkBox* row, GtkLabel* message,
                     GtkWidget* stop, std::function<void()> update_alignment) {
  auto* icon = IconForWindow(window, 18);
  gtk_box_set_spacing(row, 6);
  gtk_box_pack_start(row, icon, FALSE, FALSE, 0);
  gtk_box_reorder_child(row, icon, 0);
  gtk_widget_show(icon);
  gtk_box_set_child_packing(row, GTK_WIDGET(message), TRUE, TRUE, 0,
                            GTK_PACK_START);
  gtk_label_set_xalign(message, 0);
  gtk_label_set_line_wrap(message, TRUE);
  gtk_label_set_line_wrap_mode(message, PANGO_WRAP_WORD_CHAR);
  auto* pause = gtk_button_new();
  gtk_widget_set_no_show_all(pause, TRUE);
  gtk_box_pack_end(row, pause, FALSE, FALSE, 0);
  auto* more = gtk_toggle_button_new();
  gtk_box_pack_end(row, more, FALSE, FALSE, 0);
  gtk_widget_show(more);

  auto* style = gtk_css_provider_new();
  gtk_css_provider_load_from_data(
      style, "button { min-width: 14px; min-height: 22px; padding: 2px 8px; }",
      -1, nullptr);
  GList* children = gtk_container_get_children(GTK_CONTAINER(row));
  for (GList* item = children; item; item = item->next) {
    auto* widget = GTK_WIDGET(item->data);
    if (GTK_IS_BUTTON(widget)) {
      gtk_widget_set_valign(widget, GTK_ALIGN_CENTER);
      gtk_style_context_add_provider(gtk_widget_get_style_context(widget),
                                     GTK_STYLE_PROVIDER(style),
                                     GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
  }
  g_list_free(children);
  g_object_unref(style);
  gtk_style_context_add_class(gtk_widget_get_style_context(stop),
                              GTK_STYLE_CLASS_DESTRUCTIVE_ACTION);

  gtk_widget_show_all(GTK_WIDGET(row));
  auto refresh = [window, row, message, more, pause, stop, update_alignment] {
    if (update_alignment) {
      update_alignment();
    }
    const bool expanded = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(more));
    const bool paused = ManualControl::Get().paused();
    gtk_button_set_label(GTK_BUTTON(pause),
                         Tr(paused ? Id::kResumeRemote : Id::kPauseRemote));
    // A portal pointer and a physical click have the same origin on Wayland.
    gtk_widget_set_visible(pause, expanded && !HostUsesWayland());
    gtk_window_set_title(window, Tr(Id::kSharingTitle));
    auto* text = g_markup_printf_escaped(
        "<b>%s</b>%s%s",
        std::string(Tr(paused ? Id::kSharingPaused : Id::kSharingHeading)).c_str(),
        expanded ? "\n" : "",
        expanded ? std::string(Tr(HostUsesWayland() ? Id::kSharingWaylandDetail
                                                   : Id::kSharingDetail)).c_str()
                 : "");
    gtk_label_set_markup(message, text);
    g_free(text);
    gtk_button_set_label(GTK_BUTTON(more),
                         Tr(expanded ? Id::kSharingLess : Id::kSharingMore));
    gtk_button_set_label(GTK_BUTTON(stop), Tr(Id::kStopSharing));

    auto* display = gtk_widget_get_display(GTK_WIDGET(window));
    auto* monitor = gdk_display_get_primary_monitor(display);
    if (!monitor) {
      monitor = gdk_display_get_monitor(display, 0);
    }
    GdkRectangle work = {};
    if (monitor) {
      gdk_monitor_get_workarea(monitor, &work);
    }
    gtk_orientable_set_orientation(GTK_ORIENTABLE(row),
                                   GTK_ORIENTATION_HORIZONTAL);
    gtk_label_set_max_width_chars(message, 34);
    int natural = 0;
    gtk_widget_get_preferred_width(GTK_WIDGET(row), nullptr, &natural);
    const bool narrow = work.width > 0 && natural + 30 > work.width;
    gtk_orientable_set_orientation(
        GTK_ORIENTABLE(row),
        narrow ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    if (narrow) {
      gtk_label_set_max_width_chars(message,
                                    std::max(8, (work.width - 32) / 12));
    }
    gtk_window_resize(window, 1, 1);
  };
  using Update = std::function<void()>;
  g_signal_connect_data(
      pause, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        if (!HostUsesWayland() && IsLocalGtkAction()) {
          ManualControl::Get().Toggle();
          (*static_cast<Update*>(data))();
        }
      }),
      new Update(refresh),
      +[](gpointer data, GClosure*) { delete static_cast<Update*>(data); },
      static_cast<GConnectFlags>(0));
  g_signal_connect_data(
      more, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer data) {
        (*static_cast<Update*>(data))();
      }),
      new Update(refresh),
      +[](gpointer data, GClosure*) { delete static_cast<Update*>(data); },
      static_cast<GConnectFlags>(0));
  refresh();
  loc::WatchGtkLanguage(GTK_WIDGET(window), refresh);
}

}  // namespace remote_desktop
