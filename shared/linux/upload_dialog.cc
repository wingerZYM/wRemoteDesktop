#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/linux/upload_dialog.h"

#include <algorithm>
#include <utility>
#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "base/threading/sequence_bound.h"
#include "remote_desktop/shared/conversation.h"
#include "remote_desktop/shared/linux/local_action.h"

#include "base/memory/raw_ptr.h"

using remote_desktop::l10n::Id;
namespace remote_desktop {
namespace {

// GTK 3 may restore a chooser size saved on a larger desktop. Resize only
// at first presentation, so the user can still resize or maximize it later.
gboolean FitChooserToWorkArea(GtkWidget* widget, cairo_t*, gpointer) {
  g_signal_handlers_disconnect_by_func(
      widget, reinterpret_cast<gpointer>(FitChooserToWorkArea), nullptr);
  GtkWindow* chooser = GTK_WINDOW(widget);
  GdkWindow* surface = gtk_widget_get_window(widget);
  GdkDisplay* display = gdk_window_get_display(surface);
  GdkMonitor* monitor = gdk_display_get_monitor_at_window(display, surface);
  if (!monitor) {
    return GDK_EVENT_PROPAGATE;
  }
  GdkRectangle area;
  gdk_monitor_get_workarea(monitor, &area);
  int width, height;
  gtk_window_get_size(chooser, &width, &height);
  GdkRectangle frame;
  gdk_window_get_frame_extents(surface, &frame);
  if (area.width <= 0 || area.height <= 0 ||
      (std::max(width, frame.width) <= area.width &&
       std::max(height, frame.height) <= area.height)) {
    return GDK_EVENT_PROPAGATE;
  }
  if (GDK_IS_WAYLAND_DISPLAY(display)) {
    // The compositor owns the size of a maximized Wayland toplevel.
    gtk_window_maximize(chooser);
    return GDK_EVENT_PROPAGATE;
  }
  // Keep room for the window manager's title bar and resize borders.
  width = std::min(width, std::max(1, area.width * 9 / 10));
  height = std::min(height, std::max(1, area.height * 9 / 10));
  gtk_window_resize(chooser, width, height);
  gtk_window_move(chooser, area.x + (area.width - width) / 2,
                  area.y + (area.height - height) / 2);
  return GDK_EVENT_PROPAGATE;
}

class Dialog final : public UploadDialog {
 public:
  Dialog(GtkWindow* owner, GtkLabel* result, bool picker_only = false,
         bool host = false)
      : owner_(owner), result_(result), picker_only_(picker_only),
        local_review_(host && GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default())) {}
  ~Dialog() override {
    CloseReview();
    ClosePicker();
    if (window_) {
      g_signal_handlers_disconnect_by_data(window_.get(), this);
      label_ = bar_ = nullptr;
      gtk_widget_destroy(window_.ExtractAsDangling());
    }
  }

  void Show(bool sender, std::string name, uint64_t size, Picked picked,
            base::OnceClosure cancel) override {
    sender_ = sender;
    name_ = std::move(name);
    picked_ = std::move(picked);
    cancel_ = std::move(cancel);
    if (picker_only_) {
      Choose();
      return;
    }
    l10n::ReloadLanguageForPrompt();
    gtk_widget_hide(GTK_WIDGET(result_.get()));
    window_ = gtk_dialog_new_with_buttons(
        sender ? l10n::Tr(Id::kSendFileTitle) : l10n::Tr(Id::kReceiveFileTitle),
        owner_, GTK_DIALOG_DESTROY_WITH_PARENT,
        sender ? l10n::Tr(Id::kCancel) : l10n::Tr(Id::kReject),
        GTK_RESPONSE_CANCEL,
        sender ? l10n::Tr(Id::kChooseFile) : l10n::Tr(Id::kPickDestination),
        GTK_RESPONSE_ACCEPT, nullptr);
    GtkWidget* box = gtk_dialog_get_content_area(GTK_DIALOG(window_.get()));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    std::string offer = sender ? l10n::Tr(Id::kChooseOutgoing)
                               : l10n::IncomingFileLabel(name_, size);
    label_ = gtk_label_new(offer.c_str());
    gtk_label_set_line_wrap(GTK_LABEL(label_.get()), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(label_.get()), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label_.get()), 55);
    gtk_box_pack_start(GTK_BOX(box), label_, FALSE, FALSE, 4);
    bar_ = gtk_progress_bar_new();
    gtk_box_pack_start(GTK_BOX(box), bar_, FALSE, FALSE, 4);
    gtk_widget_set_no_show_all(bar_, TRUE);
    g_signal_connect(window_.get(), "response", G_CALLBACK(OnResponse), this);
    g_signal_connect(window_.get(), "delete-event", G_CALLBACK(OnDelete), this);
    gtk_widget_show_all(window_);
    if (sender)
      Choose();
  }

  void Progress(uint64_t bytes, uint64_t size) override {
    const int percent = Percent(bytes, size);
    std::string text =
        std::string(sender_ ? l10n::Tr(Id::kSendProgress)
                            : l10n::Tr(Id::kReceiveProgress)) +
        std::to_string(percent) + "%    " +
        l10n::Message{l10n::ByteCountUnit(size),
                      std::to_string(bytes) + " / " + std::to_string(size)}
            .Render();
    gtk_label_set_text(GTK_LABEL(label_.get()), text.c_str());
    const double fraction = size ? static_cast<double>(bytes) / size : 0;
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar_.get()),
                                  std::min(0.99, fraction));
    gtk_widget_show(bar_);
  }

  void Saving() override {
    gtk_widget_hide(bar_);
    gtk_label_set_text(GTK_LABEL(label_.get()),
                       l10n::Tr(sender_ ? Id::kWaitingForSave : Id::kSavingFile));
    gtk_dialog_set_response_sensitive(GTK_DIALOG(window_.get()),
                                      GTK_RESPONSE_CANCEL, FALSE);
  }

  void Result(std::string_view status) override {
    Outcome(status, Failure::kNone, {});
  }
  void Outcome(std::string_view status, Failure failure,
               const base::FilePath& saved_path) override {
    const char* text = l10n::Tr(LocalUploadProblem(failure, status, Id::kFileFailed));
    if (status == "UPLOAD_SAVED") {
      text = l10n::Tr(Id::kFileReceived);
    } else if (status == "UPLOAD_SENT") {
      text = l10n::Tr(Id::kFileSent);
    } else if (status == "UPLOAD_CANCELED") {
      text = l10n::Tr(Id::kFileCanceled);
    } else if (status == "UPLOAD_DISCONNECTED") {
      text = l10n::Tr(Id::kFileDisconnected);
    }
    gtk_label_set_text(result_, text);
    gtk_widget_show(GTK_WIDGET(result_.get()));
  }

 private:
  static gboolean OnDelete(GtkWidget*, GdkEvent*, Dialog* self) {
    if (self->cancel_) std::move(self->cancel_).Run();
    return TRUE;
  }

  static void OnResponse(GtkDialog*, gint response, Dialog* self) {
    if (response == GTK_RESPONSE_ACCEPT) {
      if (self->picked_ && !self->picker_) self->Choose();
    } else if (self->cancel_) {
      std::move(self->cancel_).Run();
    }
  }

  void Choose() {
    l10n::ReloadLanguageForPrompt();
    picker_ = gtk_file_chooser_dialog_new(
        sender_ ? l10n::Tr(Id::kChooseOutgoing) : l10n::Tr(Id::kReceiveNewName),
        picker_only_ ? owner_.get() : GTK_WINDOW(window_.get()),
        sender_ ? GTK_FILE_CHOOSER_ACTION_OPEN : GTK_FILE_CHOOSER_ACTION_SAVE,
        l10n::Tr(Id::kCancel), GTK_RESPONSE_CANCEL,
        sender_ ? l10n::Tr(Id::kSend) : l10n::Tr(Id::kSaveIncoming),
        GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_modal(GTK_WINDOW(picker_.get()), TRUE);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(picker_.get()), TRUE);
    if (!sender_)
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(picker_.get()), name_.c_str());
    g_signal_connect(picker_.get(), "response", G_CALLBACK(OnPicked), this);
    // GTK restores its saved geometry while mapping the chooser.
    g_signal_connect_after(picker_.get(), "draw", G_CALLBACK(FitChooserToWorkArea),
                           nullptr);
    gtk_widget_show(picker_);
  }

  static void OnPicked(GtkDialog* picker, gint response, Dialog* self) {
    if (response != GTK_RESPONSE_ACCEPT) {
      if (self->cancel_) std::move(self->cancel_).Run();
      return;
    }
    gchar* filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(picker));
    if (!filename) return;
    base::FilePath path(filename);
    g_free(filename);
    if (!self->sender_ && g_file_test(path.value().c_str(),
        static_cast<GFileTest>(G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))) {
      gtk_window_set_title(GTK_WINDOW(picker), l10n::Tr(Id::kNameExists));
      return;
    }
    self->ClosePicker();
    if (self->local_review_) {
      self->Review(std::move(path));
      return;
    }
    if (self->picker_only_) {
      std::move(self->picked_).Run(std::move(path));
      return;
    }
    GtkDialog* dialog = GTK_DIALOG(self->window_.get());
    gtk_widget_hide(gtk_dialog_get_widget_for_response(dialog, GTK_RESPONSE_ACCEPT));
    gtk_button_set_label(GTK_BUTTON(gtk_dialog_get_widget_for_response(
                             dialog, GTK_RESPONSE_CANCEL)),
                         l10n::Tr(Id::kCancelTransfer));
    gtk_label_set_text(GTK_LABEL(self->label_.get()),
                       self->sender_ ? l10n::Tr(Id::kAwaitSave)
                                     : l10n::Tr(Id::kPreparingReceive));
    std::move(self->picked_).Run(std::move(path));
  }

  // The chooser only proposes a path. Even a queued click or default
  // response cannot publish it. Only a fresh local hardware-key gesture in
  // this review window authorizes the immutable path shown to the operator.
  void Review(base::FilePath path) {
    l10n::ReloadLanguageForPrompt();
    candidate_ = std::move(path);
    review_ = gtk_message_dialog_new(
        owner_, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s",
        std::string(
            l10n::Tr(sender_ ? Id::kConfirmOutgoing : Id::kConfirmIncoming))
            .c_str());
    gtk_dialog_add_button(GTK_DIALOG(review_.get()), l10n::Tr(Id::kCancel),
                          GTK_RESPONSE_CANCEL);
    gtk_window_set_title(GTK_WINDOW(review_.get()),
                         l10n::Tr(Id::kLocalFileConfirm));
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(review_.get()), "%s\n\n%s",
        candidate_.value().c_str(),
        std::string(l10n::Tr(Id::kCheckPath)).c_str());
    g_signal_connect(review_.get(), "key-press-event", G_CALLBACK(ReviewKey), this);
    g_signal_connect(review_.get(), "key-release-event", G_CALLBACK(ReviewKey), this);
    g_signal_connect(review_.get(), "focus-out-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventFocus*, Dialog* self) -> gboolean {
                       self->local_press_ = false;
                       return FALSE;
                     }), this);
    g_signal_connect(review_.get(), "response",
                     G_CALLBACK(+[](GtkDialog*, gint, Dialog* self) {
                       self->CloseReview();
                       if (self->cancel_) std::move(self->cancel_).Run();
                     }), this);
    gtk_widget_show(review_);
    gtk_window_present(GTK_WINDOW(review_.get()));
  }

  static gboolean ReviewKey(GtkWidget*, GdkEventKey* key, Dialog* self) {
    if (!IsWaylandLocalKey(key))
      return FALSE;
    if (key->type == GDK_KEY_PRESS) {
      self->local_press_ = true;
    } else if (self->local_press_ && self->picked_ && wayland_panel_open.load()) {
      self->CloseReview();
      std::move(self->picked_).Run(std::move(self->candidate_));
    }
    return TRUE;
  }

  void CloseReview() {
    if (review_) {
      local_press_ = false;
      g_signal_handlers_disconnect_by_data(review_.get(), this);
      gtk_widget_destroy(review_.ExtractAsDangling());
    }
  }

  void ClosePicker() {
    if (picker_) {
      g_signal_handlers_disconnect_by_data(picker_.get(), this);
      gtk_widget_destroy(picker_.ExtractAsDangling());
    }
  }

  raw_ptr<GtkWindow> owner_;
  raw_ptr<GtkLabel> result_;
  raw_ptr<GtkWidget> window_ = nullptr, picker_ = nullptr, label_ = nullptr, bar_ = nullptr;
  raw_ptr<GtkWidget> review_ = nullptr;
  base::FilePath candidate_;
  bool local_press_ = false;
  const bool picker_only_;
  const bool local_review_;
  bool sender_ = false;
  std::string name_;
  Picked picked_;
  base::OnceClosure cancel_;
};
// A Host transfer lives on the network sequence. Create, use and dismiss
// its native chooser on the GTK thread, including on disconnect.
class HostPicker final : public UploadDialog {
 public:
  HostPicker(scoped_refptr<base::SequencedTaskRunner> ui, GtkWindow* owner)
      : picker_(std::move(ui), owner, nullptr, true, true) {}
  void Show(bool sender, std::string name, uint64_t size, Picked picked,
            base::OnceClosure cancel) override {
    picker_.AsyncCall(&Dialog::Show).WithArgs(sender, std::move(name), size,
        base::BindPostTaskToCurrentDefault(std::move(picked)),
        base::BindPostTaskToCurrentDefault(std::move(cancel)));
  }
  void Progress(uint64_t, uint64_t) override {}

 private:
  base::SequenceBound<Dialog> picker_;
};
}  // namespace

std::unique_ptr<UploadDialog> MakeGtkHostUploadDialog(
    scoped_refptr<base::SequencedTaskRunner> ui, GtkWindow* owner) {
  return MakeConversationDialog(base::BindRepeating(
      [](scoped_refptr<base::SequencedTaskRunner> ui, GtkWindow* owner)
          -> std::unique_ptr<UploadDialog> {
        return std::make_unique<HostPicker>(std::move(ui), owner);
      }, std::move(ui), base::Unretained(owner)));
}

std::unique_ptr<UploadDialog> MakeGtkUploadDialog(GtkWindow* owner, GtkLabel* result) {
  if (Conversation::Get().online())
    return MakeConversationDialog(base::BindRepeating(
        [](GtkWindow* window,
           GtkLabel* label) -> std::unique_ptr<UploadDialog> {
          return std::make_unique<Dialog>(window, label, true);
        },
        base::Unretained(owner), base::Unretained(result)));
  return std::make_unique<Dialog>(owner, result);
}
}  // namespace remote_desktop
