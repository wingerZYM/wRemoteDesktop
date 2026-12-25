#include "remote_desktop/shared/conversation.h"
#include "remote_desktop/app/support/ui.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/viewer/viewer_window.h"

#include <gtk/gtk.h>
#include <glib-unix.h>
#include <signal.h>

#include <cmath>
#include <memory>
#include <string>
#include <utility>

#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/functional/bind.h"
#include "remote_desktop/shared/linux/assist_icon.h"
#include "remote_desktop/shared/linux/upload_dialog.h"
#include "remote_desktop/shared/linux/conversation_panel.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/viewer/linux/gl_frame.h"
#include "remote_desktop/viewer/linux/viewer_input.h"
#include "remote_desktop/viewer/viewport.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"
#include "viewer_client.h"

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/editor.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace remote_desktop {
namespace {

class Window final : public ViewerWindow {
 public:
  Window(base::RepeatingClosure quit, bool first_frame)
      : quit_(std::move(quit)), first_frame_(first_frame) {}
  ~Window() override {
    if (stop_signal_) g_source_remove(stop_signal_);
    bar_ = resolution_ = disconnect_ = nullptr;
    menu_item_ = nullptr;
    display_menu_ = nullptr;
    panel_.Detach();
    if (chat_window_)
      gtk_widget_destroy(chat_window_.ExtractAsDangling());
    chat_ = nullptr;
    if (fallback_idle_) g_source_remove(fallback_idle_);
    stack_ = nullptr;
    gl_ = nullptr;
    cairo_ = nullptr;
    drawing_ = nullptr;
    send_ = result_ = nullptr;
    if (window_)
      gtk_widget_destroy(window_.ExtractAsDangling());
  }

  bool Open(remoting::RemotingClient* client) override {
    if (first_frame_)
      return true;
    if (!gtk_init_check(nullptr, nullptr))
      return false;
    // On launcher close, let the session dispose any in-flight file transfer.
    stop_signal_ = g_unix_signal_add(SIGTERM, [](gpointer data) -> gboolean {
      static_cast<Window*>(data)->quit_.Run();
      return G_SOURCE_CONTINUE;
    }, this);
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    SetAssistWindowIcon(GTK_WINDOW(window_.get()));
    gtk_window_set_title(GTK_WINDOW(window_.get()), loc::WindowTitle(Id::kDesktopTitle).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_.get()), 960, 540);
    client_ = client;
    prefs::SetActions([this] { return prefs::Screens(client_.get()); });
    // Keep one input/focus widget when resizing switches the visible renderer.
    drawing_ = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(drawing_.get()), FALSE);
    gtk_event_box_set_above_child(GTK_EVENT_BOX(drawing_.get()), TRUE);
    stack_ = gtk_stack_new();
    cairo_ = gtk_drawing_area_new();
    gl_ = gtk_gl_area_new();
    gtk_widget_set_no_show_all(gl_, TRUE);
    gtk_gl_area_set_required_version(GTK_GL_AREA(gl_.get()), 3, 2);
    gtk_gl_area_set_auto_render(GTK_GL_AREA(gl_.get()), FALSE);
    gtk_stack_add_named(GTK_STACK(stack_.get()), cairo_, "cairo");
    gtk_stack_add_named(GTK_STACK(stack_.get()), gl_, "gl");
    gtk_container_add(GTK_CONTAINER(drawing_.get()), stack_);
    g_signal_connect(gl_.get(), "realize", G_CALLBACK(OnGlRealize), this);
    g_signal_connect(gl_.get(), "unrealize", G_CALLBACK(OnGlUnrealize), this);
    g_signal_connect(gl_.get(), "render", G_CALLBACK(OnGlRender), this);
    g_signal_connect_after(drawing_.get(), "size-allocate", G_CALLBACK(OnResize), this);
    g_signal_connect(drawing_.get(), "notify::scale-factor", G_CALLBACK(OnScale), this);
    gtk_widget_set_can_focus(drawing_, TRUE);
    gtk_widget_add_events(drawing_, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK |
                          GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget* bar = gtk_menu_bar_new();
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), support::GtkMenu(GTK_WINDOW(window_.get())));
    bar_ = bar;
    menu_item_ = gtk_menu_item_new_with_label(Tr(Id::kDisplay));
    display_menu_ = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_item_.get()), display_menu_);
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), menu_item_);
    resolution_ = gtk_menu_item_new_with_label("");
    gtk_widget_set_sensitive(resolution_, FALSE);
    gtk_widget_set_hexpand(resolution_, TRUE);
    gtk_label_set_xalign(GTK_LABEL(gtk_bin_get_child(GTK_BIN(resolution_.get()))), 0);
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), resolution_);
    send_ = gtk_menu_item_new_with_label(Tr(Id::kSendFile));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), send_);
    gtk_widget_set_no_show_all(send_, TRUE);
    g_signal_connect(send_.get(), "activate", G_CALLBACK(OnSend), this);
    gtk_widget_set_sensitive(menu_item_, FALSE);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
    chat_ = gtk_menu_item_new_with_label(Tr(Id::kChat));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), chat_);
    disconnect_ = gtk_menu_item_new_with_label(Tr(Id::kDisconnect));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), disconnect_);
    g_signal_connect(disconnect_, "activate", G_CALLBACK(+[](GtkMenuItem*, Window* self) {
      self->input_.Release(self->client_ ? self->client_->input() : nullptr);
      Status("LOCAL_DISCONNECT");
      self->quit_.Run();
    }), this);
    gtk_widget_set_no_show_all(chat_, TRUE);
    g_signal_connect(
        chat_, "activate", G_CALLBACK(+[](GtkMenuItem*, Window* self) {
          self->input_.Release(self->client_ ? self->client_->input()
                                             : nullptr);
          self->ToggleChat();
        }),
        this);
    gtk_box_pack_start(GTK_BOX(box), drawing_, TRUE, TRUE, 0);
    chat_window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    SetAssistWindowIcon(GTK_WINDOW(chat_window_.get()));
    gtk_window_set_title(GTK_WINDOW(chat_window_.get()), Tr(Id::kChat));
    gtk_window_set_default_size(GTK_WINDOW(chat_window_.get()), 460, 400);
    gtk_window_set_transient_for(GTK_WINDOW(chat_window_.get()), GTK_WINDOW(window_.get()));
    g_signal_connect(chat_window_.get(), "delete-event",
                     G_CALLBACK(gtk_widget_hide_on_delete), nullptr);
    auto* conversation = panel_.Create(base::BindRepeating(
        &Window::SendFromPanel, base::Unretained(this)));
    gtk_container_add(GTK_CONTAINER(chat_window_.get()), conversation);
    gtk_widget_show(conversation);
    g_signal_connect(drawing_.get(), "focus-out-event", G_CALLBACK(OnInput),
                     this);
    result_ = gtk_label_new("");
    gtk_widget_set_no_show_all(result_, TRUE);
    gtk_box_pack_start(GTK_BOX(box), result_, FALSE, FALSE, 2);
    client_->SetFileDialogs(base::BindRepeating(&Window::MakeFileDialog,
                                               base::Unretained(this)));
    gtk_container_add(GTK_CONTAINER(window_.get()), box);
    g_signal_connect(cairo_.get(), "draw", G_CALLBACK(OnDraw), this);
    // Use the canvas for coordinates and GTK's implicit button grab. Listen
    // for keys on the toplevel before GtkWindow handles Tab and accelerators.
    for (const char* signal : {"motion-notify-event", "button-press-event",
                               "button-release-event", "scroll-event", "grab-broken-event"})
      g_signal_connect(drawing_.get(), signal, G_CALLBACK(OnInput), this);
    for (const char* signal : {"key-press-event", "key-release-event", "focus-out-event"})
      g_signal_connect(window_.get(), signal, G_CALLBACK(OnInput), this);
    g_signal_connect(window_.get(), "delete-event", G_CALLBACK(OnClose), this);
    return true;
  }

  void Pump() override {
    if (!first_frame_) {
      loc::RefreshLanguage();
      const bool paused = remote_desktop::ChatChannel::ViewerPaused();
      if (paused_ != paused || language_ != loc::EffectiveLanguage()) {
        paused_ = paused;
        language_ = loc::EffectiveLanguage();
        gtk_window_set_title(GTK_WINDOW(window_.get()), loc::WindowTitle(paused ? Id::kDesktopPaused : Id::kDesktopTitle).c_str());
        gtk_menu_item_set_label(GTK_MENU_ITEM(menu_item_.get()), Tr(Id::kDisplay));
        gtk_menu_item_set_label(GTK_MENU_ITEM(disconnect_.get()), Tr(Id::kDisconnect));
        gtk_menu_item_set_label(GTK_MENU_ITEM(send_.get()), Tr(Id::kSendFile));
        gtk_window_set_title(GTK_WINDOW(chat_window_.get()), Tr(Id::kChat));
        if (client_) UpdateDisplayMenu();
      }
      if (client_) {
        chat_seen_ |= Conversation::Get().online();
        panel_.Refresh(client_->CanSendFile());
        gtk_widget_set_visible(chat_, chat_seen_);
        std::string label = Tr(Id::kChat);
        if (panel_.unread())
          label += " (" + std::to_string(panel_.unread()) + ")";
        if (label != gtk_menu_item_get_label(GTK_MENU_ITEM(chat_.get())))
          gtk_menu_item_set_label(GTK_MENU_ITEM(chat_.get()), label.c_str());
        gtk_widget_set_visible(send_,
                               !chat_seen_ && client_->upload_available());
        gtk_widget_set_sensitive(send_, client_->CanSendFile());
      }
      if (client_ && menu_revision_ != client_->displays().revision())
        UpdateDisplayMenu();
      while (gtk_events_pending())
        gtk_main_iteration_do(FALSE);
    }
  }
  void Detach() override {
    input_.Release(client_ ? client_->input() : nullptr);
    prefs::SetActions({});
    client_ = nullptr;
  }
  void OnDisplayChanged() override {
    input_.Release(client_ ? client_->input() : nullptr);
    frame_.reset();
    if (resolution_)
      gtk_menu_item_set_label(GTK_MENU_ITEM(resolution_.get()), "");
    displayed_ = false;
    if (drawing_) QueuePaint();
  }
  bool saw_frame() const override { return saw_frame_; }
  void OnConnected() override { Status("CONNECTED"); }
  void OnConnectionFailed() override {
    Status("CONNECTION_FAILED");
    quit_.Run();
  }
  void OnDisconnected() override { quit_.Run(); }
  PixelFormat GetPixelFormat() override { return FORMAT_BGRA; }

  std::unique_ptr<webrtc::DesktopFrame> AllocateFrame(
      const webrtc::DesktopSize& size) override {
    return std::make_unique<webrtc::BasicDesktopFrame>(size, webrtc::FOURCC_ARGB);
  }

  void DrawFrame(std::unique_ptr<webrtc::DesktopFrame> frame,
                 base::OnceClosure done) override {
    if (frame && frame->data() && !frame->size().is_empty()) {
      diagnostics::ReceivedFrame(frame->size().width(), frame->size().height(),
                                 frame_serial_ + 1);
      if (resolution_ && (!frame_ || !frame_->size().equals(frame->size()))) {
        const std::string size = std::to_string(frame->size().width()) + " × " +
                                 std::to_string(frame->size().height());
        gtk_menu_item_set_label(GTK_MENU_ITEM(resolution_.get()), size.c_str());
      }
      frame_ = std::move(frame);
      ++frame_serial_;
      if (!saw_frame_) {
        saw_frame_ = true;
        if (window_) {
          gtk_widget_show_all(gtk_bin_get_child(GTK_BIN(window_.get())));
          SizeToFrame();
          gtk_widget_show(window_);
          gtk_widget_grab_focus(drawing_);
        }
        Status("FIRST_FRAME " + std::to_string(frame_->size().width()) + "x" +
               std::to_string(frame_->size().height()));
      }
      if (drawing_)
        QueuePaint();
    }
    std::move(done).Run();
    if (first_frame_ && saw_frame_)
      quit_.Run();
  }

 private:
  void ToggleChat() {
    GtkWindow* window = GTK_WINDOW(chat_window_.get());
    if (gtk_window_is_active(window)) {
      gtk_widget_hide(chat_window_);
      gtk_window_present(GTK_WINDOW(window_.get()));
      gtk_widget_grab_focus(drawing_);
    } else {
      panel_.Present();
    }
  }

  std::unique_ptr<UploadDialog> MakeFileDialog() {
    auto* owner = Conversation::Get().online() ? chat_window_.get() : window_.get();
    return MakeGtkUploadDialog(GTK_WINDOW(owner), GTK_LABEL(result_.get()));
  }

  void SizeToFrame() {
    gtk_widget_realize(window_);
    GdkWindow* surface = gtk_widget_get_window(window_);
    GdkDisplay* display = gdk_window_get_display(surface);
    GdkMonitor* monitor = gdk_display_get_monitor_at_window(display, surface);
    if (!monitor)
      return;
    GdkRectangle work{};
    gdk_monitor_get_workarea(monitor, &work);
    gint menu_height = 0;
    gtk_widget_get_preferred_height(bar_, nullptr, &menu_height);
    // Leave room for the window manager's title bar and borders.
    constexpr int kDecorationAllowance = 48;
    const auto fit = FitVideo(work.width - kDecorationAllowance,
                              work.height - menu_height - kDecorationAllowance,
                              frame_->size().width(), frame_->size().height(),
                              gdk_window_get_scale_factor(surface));
    if (fit.width && fit.height)
      gtk_window_resize(GTK_WINDOW(window_.get()), std::ceil(fit.width), std::ceil(fit.height) + menu_height);
  }

  void SendFromPanel() { OnSend(nullptr, this); }
  static void OnSend(GtkMenuItem*, Window* self) {
    if (!self->client_ || !self->client_->CanSendFile()) return;
    self->input_.Release(self->client_->input());
    if (!self->client_->SendFile()) {
      gtk_label_set_text(GTK_LABEL(self->result_.get()), Tr(Id::kCannotSend));
      gtk_widget_show(self->result_);
    }
  }

  void UpdateDisplayMenu() {
    const auto& displays = client_->displays();
    menu_revision_ = displays.revision();
    rebuilding_menu_ = true;
    GList* old = gtk_container_get_children(GTK_CONTAINER(display_menu_.get()));
    for (GList* entry = old; entry; entry = entry->next)
      gtk_widget_destroy(GTK_WIDGET(entry->data));
    g_list_free(old);
    GSList* group = nullptr;
    size_t number = 0;
    for (const auto& display : displays.items()) {
      std::string label = loc::DisplayLabel(++number, display.primary);
      GtkWidget* item = gtk_radio_menu_item_new_with_label(group, label.c_str());
      group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(item));
      g_object_set_data_full(G_OBJECT(item), "screen-id",
                             g_variant_ref_sink(g_variant_new_int64(display.id)),
                             [](gpointer data) { g_variant_unref(static_cast<GVariant*>(data)); });
      gtk_menu_shell_append(GTK_MENU_SHELL(display_menu_.get()), item);
      if (display.id == displays.selected())
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), TRUE);
      g_signal_connect(item, "toggled", G_CALLBACK(OnSelectDisplay), this);
    }
    gtk_widget_set_sensitive(menu_item_, !displays.items().empty());
    gtk_widget_show_all(display_menu_);
    rebuilding_menu_ = false;
  }

  static void OnSelectDisplay(GtkCheckMenuItem* item, Window* self) {
    if (self->rebuilding_menu_ || !self->client_ || !gtk_check_menu_item_get_active(item))
      return;
    auto* id = static_cast<GVariant*>(g_object_get_data(G_OBJECT(item), "screen-id"));
    self->client_->SelectScreen(g_variant_get_int64(id));
  }

  VideoRect VideoBounds() const {
    if (!drawing_ || !frame_)
      return {};
    return FitVideo(gtk_widget_get_allocated_width(drawing_),
                    gtk_widget_get_allocated_height(drawing_),
                    frame_->size().width(), frame_->size().height(),
                    gtk_widget_get_scale_factor(drawing_));
  }

  static gboolean OnInput(GtkWidget*, GdkEvent* event, Window* self) {
    if (!self->displayed_ || !self->frame_ || !self->client_)
      return FALSE;
    if ((event->type == GDK_KEY_PRESS || event->type == GDK_KEY_RELEASE) &&
        !gtk_widget_has_focus(self->drawing_))
      return FALSE;
    if (event->type == GDK_BUTTON_PRESS)
      gtk_widget_grab_focus(self->drawing_);
    return self->input_.Handle(*event, self->client_->input(),
                               self->client_->displays().selected(), self->VideoBounds(),
                               gtk_widget_get_scale_factor(self->drawing_));
  }

  static gboolean OnClose(GtkWidget*, GdkEvent*, Window* self) {
    self->quit_.Run();
    return TRUE;
  }

  void QueuePaint() {
    const auto rect = VideoBounds();
    const bool use_gl = !gl_failed_ && rect.width > 0 && rect.height > 0;
    if (use_gl && !gtk_widget_get_visible(gl_))
      gtk_widget_show(gl_);
    GtkWidget* target = use_gl ? gl_.get() : cairo_.get();
    if (gtk_stack_get_visible_child(GTK_STACK(stack_.get())) != target)
      gtk_stack_set_visible_child(GTK_STACK(stack_.get()), target);
    if (use_gl)
      gtk_gl_area_queue_render(GTK_GL_AREA(gl_.get()));
    else
      gtk_widget_queue_draw(cairo_);
  }
  static void OnResize(GtkWidget*, GtkAllocation*, Window* self) {
    if (self->drawing_) self->QueuePaint();
  }
  static void OnScale(GObject*, GParamSpec*, Window* self) {
    if (self->drawing_) self->QueuePaint();
  }
  void FallBack(const char* reason) {
    if (gl_failed_) return;
    gl_failed_ = true;
    LOG(WARNING) << "GtkGLArea: " << reason << ". Using Cairo.";
    // Change the child after GTK finishes realizing or painting the GL widget.
    fallback_idle_ = g_idle_add([](gpointer data) -> gboolean {
      auto* self = static_cast<Window*>(data);
      self->fallback_idle_ = 0;
      self->QueuePaint();
      return G_SOURCE_REMOVE;
    }, this);
  }
  static void OnGlRealize(GtkGLArea* area, Window* self) {
    gtk_gl_area_make_current(area);
    if (const auto* error = gtk_gl_area_get_error(area))
      self->FallBack(error->message);
  }
  static void OnGlUnrealize(GtkGLArea* area, Window* self) {
    gtk_gl_area_make_current(area);
    if (!gtk_gl_area_get_error(area)) self->renderer_.Release();
  }
  static gboolean OnGlRender(GtkGLArea* area, GdkGLContext*, Window* self) {
    if (!self->frame_ || self->gl_failed_) return FALSE;
    const auto& frame = *self->frame_;
    const int scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
    if (!self->renderer_.Paint(frame.data(), frame.size().width(), frame.size().height(),
                               frame.stride(), self->frame_serial_, self->VideoBounds(),
                               scale, gtk_widget_get_allocated_height(GTK_WIDGET(area)) * scale)) {
      self->FallBack("OpenGL frame rendering failed");
      return FALSE;
    }
    diagnostics::PaintedFrame("OpenGL", self->frame_serial_);
    self->displayed_ = true;
    return TRUE;
  }

  static gboolean OnDraw(GtkWidget*, cairo_t* cr, Window* self) {
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    if (!self->frame_)
      return TRUE;
    const auto& frame = *self->frame_;
    const int w = frame.size().width();
    const int h = frame.size().height();
    const auto rect = self->VideoBounds();
    if (rect.width && rect.height) {
      cairo_surface_t* image = cairo_image_surface_create_for_data(
          frame.data(), CAIRO_FORMAT_RGB24, w, h, frame.stride());
      cairo_save(cr);
      cairo_translate(cr, rect.x, rect.y);
      cairo_scale(cr, double(rect.width) / w, double(rect.height) / h);
      cairo_set_source_surface(cr, image, 0, 0);
      cairo_paint(cr);
      diagnostics::PaintedFrame("Cairo", self->frame_serial_);
      self->displayed_ = true;
      cairo_restore(cr);
      cairo_surface_destroy(image);
    }
    return TRUE;
  }

  base::RepeatingClosure quit_;
  const bool first_frame_;
  bool saw_frame_ = false;
  guint stop_signal_ = 0;
  raw_ptr<GtkWidget> window_ = nullptr;
  raw_ptr<GtkWidget> drawing_ = nullptr;
  raw_ptr<GtkWidget> stack_ = nullptr;
  raw_ptr<GtkWidget> cairo_ = nullptr;
  raw_ptr<GtkWidget> gl_ = nullptr;
  GlFrame renderer_;
  uint64_t frame_serial_ = 0;
  guint fallback_idle_ = 0;
  bool gl_failed_ = false;
  raw_ptr<GtkWidget> chat_window_ = nullptr;
  raw_ptr<GtkWidget> bar_ = nullptr;
  raw_ptr<GtkWidget> resolution_ = nullptr, disconnect_ = nullptr;
  raw_ptr<GtkWidget> send_ = nullptr, result_ = nullptr;
  raw_ptr<GtkWidget> menu_item_ = nullptr;
  raw_ptr<GtkWidget> display_menu_ = nullptr;
  bool paused_ = false;
  loc::Language language_ = loc::Language::kSystem;
  unsigned menu_revision_ = 0;
  bool rebuilding_menu_ = false;
  bool displayed_ = false;
  raw_ptr<remoting::RemotingClient> client_ = nullptr;
  GtkConversationPanel panel_;
  raw_ptr<GtkWidget> chat_ = nullptr;
  bool chat_seen_ = false;
  GtkViewerInput input_;
  std::unique_ptr<webrtc::DesktopFrame> frame_;
};

}  // namespace

std::unique_ptr<ViewerWindow> CreateViewerWindow(base::RepeatingClosure quit,
                                                bool first_frame) {
  return std::make_unique<Window>(std::move(quit), first_frame);
}
}  // namespace remote_desktop
