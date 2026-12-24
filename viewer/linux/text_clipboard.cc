#include "remote_desktop/viewer/text_clipboard.h"

#include <gtk/gtk.h>

#include <utility>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "remote_desktop/app/settings/preferences.h"

namespace remote_desktop {
namespace {

class GtkTextClipboard final : public TextClipboard {
 public:
  explicit GtkTextClipboard(OnCopy on_copy)
      : on_copy_(std::move(on_copy)),
        clipboard_(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD)),
        owner_(G_OBJECT(g_object_new(G_TYPE_OBJECT, nullptr))) {
    if (prefs::Session().send_text()) {
      listener_ = g_signal_connect(clipboard_.get(), "owner-change",
                                   G_CALLBACK(OwnerChanged), this);
    }
  }

  ~GtkTextClipboard() override {
    reads_.InvalidateWeakPtrs();
    if (listener_)
      g_signal_handler_disconnect(clipboard_, listener_);
    if (gtk_clipboard_get_owner(clipboard_) == owner_) {
      gtk_clipboard_store(clipboard_);
    }
    g_object_unref(owner_.ExtractAsDangling().get());
  }

  void Write(std::string_view text) override {
    reads_.InvalidateWeakPtrs();
    GtkTargetList* targets = gtk_target_list_new(nullptr, 0);
    gtk_target_list_add_text_targets(targets, 0);
    gint count;
    GtkTargetEntry* entries = gtk_target_table_new_from_list(targets, &count);
    if (gtk_clipboard_set_with_owner(clipboard_, entries, count, GetText,
                                     nullptr, owner_)) {
      g_object_set_data_full(owner_, "remote-text", g_strndup(text.data(), text.size()), g_free);
      gtk_clipboard_set_can_store(clipboard_, nullptr, 0);
    }
    gtk_target_table_free(entries, count);
    gtk_target_list_unref(targets);
  }

 private:
  static void GetText(GtkClipboard*, GtkSelectionData* data, guint, gpointer owner) {
    auto* text = static_cast<const char*>(g_object_get_data(G_OBJECT(owner), "remote-text"));
    if (text)
      gtk_selection_data_set_text(data, text, -1);
  }

  static void OwnerChanged(GtkClipboard* clipboard, GdkEventOwnerChange*, GtkTextClipboard* self) {
    self->reads_.InvalidateWeakPtrs();
    if (gtk_clipboard_get_owner(clipboard) == self->owner_)
      return;
    gtk_clipboard_request_text(clipboard, TextReceived,
                               new base::WeakPtr<GtkTextClipboard>(self->reads_.GetWeakPtr()));
  }

  static void TextReceived(GtkClipboard*, const gchar* text, gpointer data) {
    std::unique_ptr<base::WeakPtr<GtkTextClipboard>> reader(
        static_cast<base::WeakPtr<GtkTextClipboard>*>(data));
    if (*reader && text) {
      (*reader)->on_copy_.Run(std::string_view(text));
    }
  }

  OnCopy on_copy_;
  raw_ptr<GtkClipboard> clipboard_;
  raw_ptr<GObject> owner_;
  gulong listener_ = 0;
  base::WeakPtrFactory<GtkTextClipboard> reads_{this};
};
}  // namespace

std::unique_ptr<TextClipboard> TextClipboard::Create(OnCopy on_copy) {
  return std::make_unique<GtkTextClipboard>(std::move(on_copy));
}
}  // namespace remote_desktop
