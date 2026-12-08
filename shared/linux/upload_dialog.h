#pragma once

#include <gtk/gtk.h>

#include "base/task/sequenced_task_runner.h"
#include "remote_desktop/shared/upload_dialog.h"

namespace remote_desktop {
// Both widgets belong to the session window and outlive its file transfers.
std::unique_ptr<UploadDialog> MakeGtkUploadDialog(GtkWindow* owner, GtkLabel* result);
std::unique_ptr<UploadDialog> MakeGtkHostUploadDialog(
    scoped_refptr<base::SequencedTaskRunner> ui, GtkWindow* owner);
}
