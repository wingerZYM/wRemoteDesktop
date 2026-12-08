#pragma once

#include <gtk/gtk.h>
#include <functional>

namespace remote_desktop {
GtkWidget* CreateSharingPrompt(bool wayland);
void StyleSharingBar(GtkWindow* window, GtkBox* row, GtkLabel* message,
                     GtkWidget* stop, std::function<void()> update_alignment = {});
}  // namespace remote_desktop
