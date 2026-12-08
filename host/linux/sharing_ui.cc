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
  gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT);
  gtk_widget_grab_focus(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT));
  return dialog;
}

void StyleSharingBar(GtkWindow* window, GtkBox* row, GtkLabel* message,
                     GtkWidget* stop, std::function<void()> update_alignment) {

  auto* icon = IconForWindow(window, 30);
  gtk_box_pack_start(row, icon, FALSE, FALSE, 0);
  gtk_box_reorder_child(row, icon, 0);
  gtk_widget_show(icon);
  gtk_label_set_xalign(message, 0);
  auto refresh = [window, message, stop, update_alignment] {
    if (update_alignment) update_alignment();
    gtk_window_set_title(window, Tr(Id::kSharingTitle));
    auto* text = g_markup_printf_escaped(
        "<b>%s</b>\n%s", std::string(Tr(Id::kSharingHeading)).c_str(),
        std::string(Tr(Id::kSharingDetail)).c_str());
    gtk_label_set_markup(message, text);
    g_free(text);
    gtk_button_set_label(GTK_BUTTON(stop), Tr(Id::kStopSharing));
  };
  refresh();
  loc::WatchGtkLanguage(GTK_WIDGET(window), refresh);
  gtk_style_context_add_class(gtk_widget_get_style_context(stop),
                              GTK_STYLE_CLASS_DESTRUCTIVE_ACTION);
}

}  // namespace remote_desktop
