#pragma once

#include <gtk/gtk.h>

#include <functional>

#include "remote_desktop/app/l10n/language.h"

namespace remote_desktop::l10n {
// The widget owns its callbacks and stops watching when destroyed.
void WatchGtkLanguage(GtkWidget* owner, std::function<void()> update);
void InstallGtkLauncherMenu(GtkWindow* window,
                            GtkWidget* content,
                            Id caption_id,
                            std::function<void()> update);
}  // namespace remote_desktop::l10n
