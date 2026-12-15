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
.wrd-code { font-family: monospace; font-size: 25px; font-weight: 600; padding: 0 10px; border-radius: 7px; }
.wrd-launcher:not(.wrd-contrast) {
  background-color: #f7f8fc;
  color: #182038;
}
.wrd-launcher:not(.wrd-contrast) headerbar {
  min-height: 50px;
  padding: 0 18px;
  background-color: #fff;
  color: #182038;
  border-bottom: 1px solid #dce1eb;
}
.wrd-launcher .wrd-caption { font-size: 16px; font-weight: bold; }
.wrd-launcher .wrd-version { font-size: 12px; }
.wrd-body { padding: 23px 25px; }
.wrd-card { border-radius: 12px; border: 1px solid alpha(@theme_fg_color, 0.22); }
.wrd-content { padding: 16px 21px 20px; }
.wrd-title { font-size: 22px; font-weight: bold; }
.wrd-detail { font-size: 14px; min-height: 36px; }
.wrd-hint, .wrd-state, .wrd-privacy, .wrd-clock { font-size: 13px; }
.wrd-state, .wrd-hint { font-weight: 600; }
.wrd-hint { min-height: 40px; }
.wrd-invitation { min-height: 38px; padding: 0 11px; border-radius: 7px; font-size: 15px; }
.wrd-host-art, .wrd-viewer-art { border-radius: 11px 11px 0 0; }
.wrd-launcher:not(.wrd-contrast) .wrd-host-art { color: #3055b8; background-color: #edf1ff; }
.wrd-launcher:not(.wrd-contrast) .wrd-viewer-art { color: #24776a; background-color: #e5f4f0; }
.wrd-launcher:not(.wrd-contrast) .wrd-card {
  background-color: white; border-color: #dce1eb; color: #182038;
}
.wrd-launcher:not(.wrd-contrast) .wrd-hint, .wrd-launcher:not(.wrd-contrast) .wrd-clock { color: #3055b8; }
.wrd-launcher:not(.wrd-contrast) .wrd-invitation, .wrd-launcher:not(.wrd-contrast) .wrd-code {
  background-color: white; background-image: none; color: #182038;
  border: 1px solid #bfc9d9; box-shadow: none;
}
.wrd-launcher:not(.wrd-contrast) .wrd-invitation:focus { border-color: #3055b8; box-shadow: 0 0 0 1px #3055b8; }
.wrd-launcher:not(.wrd-contrast) .wrd-detail,
.wrd-launcher:not(.wrd-contrast) .wrd-state { color: #536078; }
.wrd-launcher button.wrd-primary, button.wrd-outline, button.wrd-stop {
  background-image: none; box-shadow: none; text-shadow: none; border-radius: 7px;
  font-size: 14px; font-weight: 600; min-height: 38px; padding: 0 14px;
}
.wrd-launcher:not(.wrd-contrast) button.wrd-outline {
  background-color: #f7f9ff; color: #3055b8; border: 1px solid #a7b8e6;
}
.wrd-launcher:not(.wrd-contrast) button.wrd-outline:hover { background-color: #edf1ff; }
.wrd-launcher:not(.wrd-contrast) button.wrd-primary:not(:disabled) {
  background-color: #2d50b3; color: white; border: 1px solid #2d50b3;
}
.wrd-launcher:not(.wrd-contrast) button.wrd-primary:hover:not(:disabled) { background-color: #23469f; }
.wrd-launcher:not(.wrd-contrast) button.wrd-primary:disabled,
.wrd-launcher:not(.wrd-contrast) button.wrd-outline:disabled {
  background-color: #edf0f6; color: #778196; border: 1px solid #dce1eb;
}
.wrd-launcher:not(.wrd-contrast) button.wrd-stop:not(:disabled) {
  background-color: #fff0f2; color: #a22e42; border: 1px solid #eabfc7;
}
.wrd-launcher:not(.wrd-contrast) .wrd-footer {
  background-color: white; color: #536078; padding: 15px 25px; border-top: 1px solid #dce1eb;
}
.wrd-launcher:not(.wrd-contrast) .wrd-banner {
  padding: 10px 15px; border-left: 3px solid #3055b8; color: #253b70; background-color: #edf1ff;
}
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

}  // namespace remote_desktop
