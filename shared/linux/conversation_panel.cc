#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/linux/conversation_panel.h"

#include "remote_desktop/shared/linux/local_action.h"
#include "remote_desktop/shared/conversation_style.h"

using remote_desktop::l10n::Id;
namespace remote_desktop {
namespace {
bool ShowInFolder(const base::FilePath& path) {
  gchar* uri = g_filename_to_uri(path.value().c_str(), nullptr, nullptr);
  if (!uri)
    return false;
  auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  const gchar* uris[] = {uri, nullptr};
  // Use the file manager's selection API. Fall back only to the directory.
  GVariant* result = bus ? g_dbus_connection_call_sync(
      bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
      "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(^ass)", uris, ""),
      nullptr, G_DBUS_CALL_FLAGS_NONE, 1500, nullptr, nullptr) : nullptr;
  g_clear_object(&bus);
  g_free(uri);
  if (result) {
    g_variant_unref(result);
    return true;
  }
  gchar* folder = g_filename_to_uri(path.DirName().value().c_str(), nullptr, nullptr);
  const bool ok = folder && g_app_info_launch_default_for_uri(folder, nullptr, nullptr);
  g_free(folder);
  return ok;
}
void Style(GtkWidget* widget, const char* name) {
  gtk_style_context_add_class(gtk_widget_get_style_context(widget), name);
}
void InstallStyles() {
  static const bool installed = [] {
    auto* css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, R"CSS(
.wrd-history { background-color: @theme_bg_color; padding: 10px; }
.wrd-incoming, .wrd-outgoing {
  padding: 6px 10px; border-radius: 8px;
  border: 1px solid alpha(@theme_fg_color, 0.14);
  background-color: @theme_base_color; color: @theme_text_color;
}
.wrd-outgoing { background-color: mix(@theme_base_color, #53aa94, 0.20); }
.wrd-time { font-size: 0.85em; opacity: 0.78; }
.wrd-saved { border-color: #438466; }
.wrd-failed { border-color: #ae5555; }
)CSS",
                                    -1, nullptr);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    return true;
  }();
  (void)installed;
}
}  // namespace

GtkConversationPanel::GtkConversationPanel() = default;
GtkConversationPanel::~GtkConversationPanel() = default;

GtkWidget* GtkConversationPanel::Create(base::RepeatingClosure send_file, bool host) {
  host_ = host;
  send_file_ = std::move(send_file);
  box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_size_request(box_, 275, -1);
  gtk_container_set_border_width(GTK_CONTAINER(box_.get()), 8);
  gtk_widget_set_no_show_all(box_, TRUE);
  InstallStyles();
  scroll_ = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll_.get()),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_box_pack_start(GTK_BOX(box_.get()), scroll_, TRUE, TRUE, 0);
  history_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  atk_object_set_name(gtk_widget_get_accessible(history_),
                      l10n::Tr(Id::kChatHistory));
  Style(history_, "wrd-history");
  gtk_container_add(GTK_CONTAINER(scroll_.get()), history_);
  gtk_widget_show_all(scroll_);
  auto* adjustment =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll_.get()));
  g_signal_connect(
      adjustment, "value-changed",
      G_CALLBACK(+[](GtkAdjustment* a, GtkConversationPanel* self) {
        self->follow_ =
            gtk_adjustment_get_value(a) + gtk_adjustment_get_page_size(a) >=
            gtk_adjustment_get_upper(a) - 2;
      }),
      this);
  g_signal_connect(
      adjustment, "changed",
      G_CALLBACK(+[](GtkAdjustment* a, GtkConversationPanel* self) {
        if (self->follow_)
          gtk_adjustment_set_value(
              a, gtk_adjustment_get_upper(a) - gtk_adjustment_get_page_size(a));
      }),
      this);

  auto* input_scroll = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(input_scroll),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_size_request(input_scroll, -1, 40);
  gtk_box_pack_start(GTK_BOX(box_.get()), input_scroll, FALSE, TRUE, 0);
  edit_ = gtk_text_view_new();
  atk_object_set_name(gtk_widget_get_accessible(edit_),
                      l10n::Tr(Id::kChatInput));
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(edit_.get()), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(edit_.get()), FALSE);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(edit_.get()), 8);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(edit_.get()), 6);
  gtk_container_add(GTK_CONTAINER(input_scroll), edit_);
  gtk_widget_show_all(input_scroll);
  g_signal_connect(edit_, "key-press-event", G_CALLBACK(Key), this);
  g_signal_connect(edit_, "preedit-changed",
                   G_CALLBACK(+[](GtkTextView*, gchar* str, gpointer data) {
                     static_cast<GtkConversationPanel*>(data)->composing_ =
                         str && *str;
                   }),
                   this);
  auto* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(box_.get()), bar, FALSE, TRUE, 0);
  file_ = gtk_button_new_with_label(l10n::Tr(Id::kSendFile));
  send_ = gtk_button_new_with_label(l10n::Tr(Id::kSend));
  Style(send_, GTK_STYLE_CLASS_SUGGESTED_ACTION);
  gtk_box_pack_start(GTK_BOX(bar), file_, FALSE, FALSE, 0);
  gtk_box_pack_end(GTK_BOX(bar), send_, FALSE, FALSE, 0);
  g_signal_connect(file_, "clicked", G_CALLBACK(Click), this);
  g_signal_connect(send_, "clicked", G_CALLBACK(Click), this);
  gtk_widget_show_all(bar);
  return box_;
}
void GtkConversationPanel::Detach() {
  if (scroll_) {
    auto* adjustment =
        gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll_.get()));
    g_signal_handlers_disconnect_by_data(adjustment, this);
  }
  rows_.clear();
  box_ = history_ = edit_ = send_ = file_ = scroll_ = nullptr;
}
void GtkConversationPanel::PauseWaylandHostInput() {
  // Block portal injection before either open path maps local file controls.
  if (host_ && GDK_IS_WAYLAND_DISPLAY(gtk_widget_get_display(box_)) &&
      !wayland_panel_open.exchange(true))
    Conversation::Get().SetEditing(true);
}

void GtkConversationPanel::Present() {
  PauseWaylandHostInput();
  gtk_window_present(GTK_WINDOW(gtk_widget_get_toplevel(box_)));
  gtk_widget_grab_focus(edit_);
}
void GtkConversationPanel::Send() {
  GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(edit_.get()));
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buf, &start, &end);
  gchar* text = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
  if (Conversation::Get().Send(text))
    gtk_text_buffer_set_text(buf, "", 0);
  else
    gtk_widget_error_bell(edit_);
  g_free(text);
}
gboolean GtkConversationPanel::Key(GtkWidget* widget,
                                   GdkEventKey* event,
                                   GtkConversationPanel* self) {
  if (self->host_ && !IsLocalGtkAction())
    return TRUE;
  if ((event->keyval != GDK_KEY_Return && event->keyval != GDK_KEY_KP_Enter) ||
      (event->state & GDK_SHIFT_MASK))
    return FALSE;
  if (self->composing_)
    return FALSE;
  if (gtk_text_view_im_context_filter_keypress(GTK_TEXT_VIEW(widget), event))
    return TRUE;
  self->Send();
  return TRUE;
}
void GtkConversationPanel::Click(GtkButton* button,
                                 GtkConversationPanel* self) {
  if (self->host_ && !IsLocalGtkAction())
    return;
  GtkWidget* widget = GTK_WIDGET(button);
  if (widget == self->send_)
    self->Send();
  else if (widget == self->file_)
    self->send_file_.Run();
}

GtkConversationPanel::Row GtkConversationPanel::NewRow(
    const Conversation::Entry& entry) {
  Row row{};
  const auto side = entry.outgoing() ? GTK_ALIGN_END : GTK_ALIGN_START;
  row.box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  row.date = gtk_label_new(entry.date.c_str());
  Style(row.date, "wrd-time");
  gtk_box_pack_start(GTK_BOX(row.box), row.date, FALSE, FALSE, 3);
  row.bubble = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_halign(row.bubble, side);
  if (entry.outgoing())
    gtk_widget_set_margin_start(row.bubble, 42);
  else
    gtk_widget_set_margin_end(row.bubble, 42);
  Style(row.bubble, entry.outgoing() ? "wrd-outgoing" : "wrd-incoming");
  gtk_box_pack_start(GTK_BOX(row.box), row.bubble, FALSE, FALSE, 0);
  row.body = gtk_label_new(nullptr);
  gtk_label_set_selectable(GTK_LABEL(row.body), TRUE);
  gtk_widget_set_can_focus(row.body, FALSE);
  gtk_label_set_xalign(GTK_LABEL(row.body), 0);
  gtk_label_set_line_wrap(GTK_LABEL(row.body), TRUE);
  gtk_label_set_line_wrap_mode(GTK_LABEL(row.body), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars(GTK_LABEL(row.body), 42);
  if (entry.kind == Conversation::Kind::kFile) {
    auto* details = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    auto* icon = gtk_image_new_from_icon_name("text-x-generic-symbolic",
                                              GTK_ICON_SIZE_LARGE_TOOLBAR);
    gtk_widget_set_valign(icon, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(details), icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(details), row.body, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row.bubble), details, FALSE, FALSE, 0);
  } else {
    gtk_box_pack_start(GTK_BOX(row.bubble), row.body, FALSE, FALSE, 0);
  }
  row.caption = gtk_label_new(nullptr);
  gtk_widget_set_halign(row.caption, side);
  Style(row.caption, "wrd-time");
  gtk_box_pack_start(GTK_BOX(row.box), row.caption, FALSE, FALSE, 0);
  if (entry.kind == Conversation::Kind::kFile) {
    row.progress = gtk_progress_bar_new();
    gtk_widget_set_no_show_all(row.progress, TRUE);
    gtk_box_pack_start(GTK_BOX(row.bubble), row.progress, FALSE, FALSE, 0);
    row.actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_halign(row.actions, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(row.bubble), row.actions, FALSE, FALSE, 0);
    for (bool accept : {true, false}) {
      GtkWidget* button = gtk_button_new_with_label(
          accept ? l10n::Tr(Id::kPickDestination) : l10n::Tr(Id::kReject));
      gtk_box_pack_start(GTK_BOX(row.actions), button, FALSE, FALSE, 0);
      struct Action {
        uint64_t id;
        bool host, accept;
      };
      g_signal_connect_data(
          button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
            auto& action = *static_cast<Action*>(data);
            if (g_object_get_data(G_OBJECT(button), "wrd-reveal")) {
              if (IsLocalGtkAction(action.host))
                Conversation::Get().RevealFile(action.id, ShowInFolder);
              return;
            }
            if (!action.host || IsLocalGtkAction())
              Conversation::Get().FileAction(action.id, action.accept);
          }),
          new Action{entry.id, host_, accept},
          +[](gpointer p, GClosure*) { delete static_cast<Action*>(p); },
          static_cast<GConnectFlags>(0));
    }
  }
  gtk_box_pack_start(GTK_BOX(history_.get()), row.box, FALSE, FALSE, 0);
  gtk_widget_show_all(row.box);
  return row;
}

void GtkConversationPanel::RenderHistory(const Conversation::View& next) {
  SyncConversationRows(
      view_, next,
      [&](uint64_t id) {
        gtk_widget_destroy(rows_.at(id).box);
        rows_.erase(id);
      },
      [&](const Conversation::Entry& entry, bool added, bool day, bool accept,
          bool cancel) {
        if (added)
          rows_.emplace(entry.sequence, NewRow(entry));
        const auto& row = rows_.at(entry.sequence);
        gtk_widget_set_visible(row.date, day);
        if (day)
          gtk_label_set_text(GTK_LABEL(row.date),
                             next.DateLabel(entry).c_str());
        const auto body = entry.Body();
        if (body != gtk_label_get_text(GTK_LABEL(row.body)))
          gtk_label_set_text(GTK_LABEL(row.body), body.c_str());
        gtk_label_set_text(GTK_LABEL(row.caption), entry.Caption().c_str());
        if (row.actions) {
          gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(row.progress), entry.progress_percent / 100.0);
          gtk_widget_set_visible(row.progress, entry.file_phase == Conversation::FilePhase::kTransferring);
          auto* buttons =
              gtk_container_get_children(GTK_CONTAINER(row.actions));
          g_object_set_data(G_OBJECT(buttons->data), "wrd-reveal",
                            GINT_TO_POINTER(entry.can_reveal));
          gtk_button_set_label(GTK_BUTTON(buttons->data),
                               l10n::Tr(entry.can_reveal ? Id::kShowInFolder
                                                        : Id::kPickDestination));
          gtk_widget_set_visible(GTK_WIDGET(buttons->data),
                                 accept || entry.can_reveal);
          auto* reject = GTK_BUTTON(buttons->next->data);
          gtk_button_set_label(reject, accept ? l10n::Tr(Id::kReject)
                                              : l10n::Tr(Id::kCancelTransfer));
          gtk_widget_set_visible(GTK_WIDGET(reject), cancel);
          g_list_free(buttons);
          gtk_widget_set_visible(row.actions, accept || cancel || entry.can_reveal);
          if (entry.file_phase == Conversation::FilePhase::kSaved)
            Style(row.bubble, "wrd-saved");
          if (entry.file_phase == Conversation::FilePhase::kFailed)
            Style(row.bubble, "wrd-failed");
        }
      });
}

void GtkConversationPanel::Refresh(bool can_send_file) {
  auto* window = GTK_WINDOW(gtk_widget_get_toplevel(box_));
  Conversation::View next;
  if (Conversation::Get().Read(view_.revision, &next, view_.language)) {
    if (view_.language != next.language) {
      gtk_button_set_label(GTK_BUTTON(file_.get()), l10n::Tr(Id::kSendFile));
      gtk_button_set_label(GTK_BUTTON(send_.get()), l10n::Tr(Id::kSend));
      atk_object_set_name(gtk_widget_get_accessible(history_),
                          l10n::Tr(Id::kChatHistory));
      atk_object_set_name(gtk_widget_get_accessible(edit_),
                          l10n::Tr(Id::kChatInput));
    }
    const bool incoming = next.reveals > view_.reveals;
    RenderHistory(next);
    view_ = std::move(next);
    gtk_widget_set_sensitive(edit_, view_.online);
    gtk_widget_set_sensitive(send_, view_.online);
    if (incoming) {
      auto* widget = GTK_WIDGET(window);
      auto* surface = gtk_widget_get_window(widget);
      const bool minimized =
          surface && (gdk_window_get_state(surface) & GDK_WINDOW_STATE_ICONIFIED);
      if (!gtk_widget_get_visible(widget) || minimized) {
        PauseWaylandHostInput();
        follow_ = true;
        gtk_window_set_focus_on_map(window, FALSE);
        if (minimized)
          gtk_window_deiconify(window);
        gtk_widget_show(widget);
        gtk_window_set_focus_on_map(window, TRUE);
        auto* position = gtk_scrolled_window_get_vadjustment(
            GTK_SCROLLED_WINDOW(scroll_.get()));
        gtk_adjustment_set_value(position, gtk_adjustment_get_upper(position));
      }
    }
  }
  if (gtk_window_is_active(window))
    seen_ = view_.notices;
  gtk_widget_set_sensitive(file_, can_send_file && !view_.file_id);
}
}  // namespace remote_desktop
