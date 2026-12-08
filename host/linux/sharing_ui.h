#pragma once

#include <gtk/gtk.h>

namespace remote_desktop {
GtkWidget* CreateSharingPrompt(bool wayland);
void StyleSharingBar(GtkWindow* window, GtkBox* row, GtkLabel* message,
                     GtkWidget* stop);
}  // namespace remote_desktop
