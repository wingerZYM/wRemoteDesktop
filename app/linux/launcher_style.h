#pragma once

#include <gtk/gtk.h>

namespace remote_desktop {

inline void LauncherStyle(GtkWidget* widget, const char* name) {
  gtk_style_context_add_class(gtk_widget_get_style_context(widget), name);
}

// Limit the stylesheet to launcher windows. The desktop theme still supplies
// focus indicators, window controls and the editable field's selection colors.
inline void InstallLauncherStyle(GtkWindow* window) {
  auto* screen = gtk_widget_get_screen(GTK_WIDGET(window));
  if (!g_object_get_data(G_OBJECT(screen), "wrd-launcher-stylesheet")) {
    auto* css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, R"CSS(
.wrd-launcher { background-color: @theme_base_color; }
.wrd-launcher headerbar {
  padding: 0 7px; min-height: 35px; box-shadow: none; background-image: none;
  background-color: mix(@theme_base_color, @theme_fg_color, 0.035);
  border-bottom: 1px solid alpha(@theme_fg_color, 0.12);
}
.wrd-launcher headerbar button { min-height: 22px; min-width: 22px; padding: 1px; }
.wrd-launcher headerbar menubar { background: transparent; box-shadow: none; border: none; }
.wrd-launcher headerbar menubar > menuitem { padding: 3px 6px; font-size: 12px; }
.wrd-caption, .wrd-heading { font-size: 13px; font-weight: 600; }
.wrd-version { font-size: 11px; opacity: 0.78; }
.wrd-main { padding: 14px 16px; }
.wrd-code { font-family: monospace; font-size: 25px; font-weight: 600;
  min-height: 34px; padding: 0 7px; border-radius: 6px; }
.wrd-readonly { border: none; background: transparent; box-shadow: none; padding: 0; }
.wrd-status { font-size: 12px; }
.wrd-dot { min-width: 7px; min-height: 7px; border-radius: 50%; background-color: currentColor; }
.wrd-footer { padding: 6px 16px; border-top: 1px solid alpha(@theme_fg_color, 0.12);
  background-color: mix(@theme_base_color, @theme_fg_color, 0.035); }
.wrd-footer expander { font-size: 13px; }
button.wrd-link { min-height: 23px; padding: 1px 2px; border: none; background: transparent;
  box-shadow: none; text-shadow: none; font-size: 13px; font-weight: 600; }
button.wrd-link:hover { text-decoration-line: underline; }
button.wrd-primary { min-height: 30px; padding: 0 12px; border-radius: 6px; font-size: 13px; font-weight: 600; }
.wrd-launcher:not(.wrd-contrast) button.wrd-primary:not(:disabled) {
  color: white; background-image: none; background-color: #075b60;
  border: 1px solid #075b60; box-shadow: none; text-shadow: none;
}
.wrd-launcher:not(.wrd-contrast) button.wrd-primary:hover:not(:disabled) { background-color: #096c71; }
.wrd-launcher:not(.wrd-contrast) button.wrd-primary:active:not(:disabled) { background-color: #054448; }
.wrd-launcher:not(.wrd-contrast) .wrd-readonly,
.wrd-launcher:not(.wrd-contrast) .wrd-link:not(:disabled),
.wrd-launcher:not(.wrd-contrast) .wrd-dot { color: mix(@theme_text_color, #08787b, 0.72); }
)CSS",
                                    -1, nullptr);
    gtk_style_context_add_provider_for_screen(
        screen, GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_set_data_full(G_OBJECT(screen), "wrd-launcher-stylesheet", css,
                           g_object_unref);
  }
  LauncherStyle(GTK_WIDGET(window), "wrd-launcher");
  auto sync = +[](GtkSettings* settings, GParamSpec*, GtkWindow* owner) {
    gchar* theme = nullptr;
    g_object_get(settings, "gtk-theme-name", &theme, nullptr);
    auto* context = gtk_widget_get_style_context(GTK_WIDGET(owner));
    if (theme && g_str_has_prefix(theme, "HighContrast")) {
      gtk_style_context_add_class(context, "wrd-contrast");
    } else {
      gtk_style_context_remove_class(context, "wrd-contrast");
    }
    g_free(theme);
  };
  auto* settings = gtk_settings_get_for_screen(screen);
  sync(settings, nullptr, window);
  g_signal_connect_object(settings, "notify::gtk-theme-name", G_CALLBACK(sync),
                          window, static_cast<GConnectFlags>(0));
}

inline GtkWidget* LauncherStatusRow(GtkWidget* label) {
  auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
  auto* dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  LauncherStyle(dot, "wrd-dot");
  gtk_widget_set_valign(dot, GTK_ALIGN_START);
  gtk_widget_set_margin_top(dot, 5);
  LauncherStyle(label, "wrd-status");
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
  gtk_box_pack_start(GTK_BOX(row), dot, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(row), label, TRUE, TRUE, 0);
  gtk_widget_set_margin_top(row, 5);
  return row;
}

}  // namespace remote_desktop
