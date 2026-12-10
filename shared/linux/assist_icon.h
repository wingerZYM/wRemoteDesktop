#pragma once

#include <gtk/gtk.h>

namespace remote_desktop {
inline GdkPixbuf* CreateAssistIcon() {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++26-extensions"
  static constexpr guint8 data[] = {
#embed "../../host/assets/assist.png"
  };
#pragma clang diagnostic pop
  GInputStream* stream = g_memory_input_stream_new_from_data(data, sizeof(data), nullptr);
  GdkPixbuf* icon = gdk_pixbuf_new_from_stream(stream, nullptr, nullptr);
  g_object_unref(stream);
  return icon;
}

inline void SetAssistWindowIcon(GtkWindow* window) {
  if (auto* icon = CreateAssistIcon()) {
    gtk_window_set_icon(window, icon);
    g_object_unref(icon);
  }
}

}  // namespace remote_desktop
