#include <gtk/gtk.h>

#include "remote_desktop/app/settings/presentation.h"
#include "remote_desktop/app/support/ui.h"

namespace remote_desktop::support {
namespace {
using l10n::Id;
using l10n::Tr;

void ApplyStyle(GtkWidget* window) {
  auto* screen = gtk_widget_get_screen(window);
  if (!g_object_get_data(G_OBJECT(screen), "wrd-preferences-css")) {
    auto* css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, R"CSS(
.wrd-preferences { background: #fff; color: #132744; font-size: 13px; }
.wrd-preferences label { color: #132744; }
.wrd-preferences .brand { padding: 0 21px; border-bottom: 1px solid #dde6f2; }
.wrd-preferences .brand label { font-weight: 600; }
.wrd-preferences .rail { padding: 16px 10px; background: #f4f7fb; border-right: 1px solid #dde6f2; }
.wrd-preferences .rail row { color: #132744; padding: 0 8px; margin-bottom: 5px; border-radius: 8px; }
.wrd-preferences .rail row:hover { background: #eaf1fa; }
.wrd-preferences .rail row:selected { background: #e0edfe; box-shadow: inset 3px 0 #1e60cb; }
.wrd-preferences .rail row:selected label, .wrd-preferences .rail row:selected { color: #1e60cb; font-weight: 600; }
.wrd-preferences .sheet { padding: 18px 24px 6px; }
.wrd-preferences .heading { font-weight: bold; font-size: 19px; }
.wrd-preferences .title { font-weight: 600; font-size: 14px; }
.wrd-preferences .detail { color: #49607f; font-size: 12px; }
.wrd-preferences .field + .field { border-top: 1px solid #dde6f2; }
.wrd-preferences .footer { padding: 13px 18px; border-top: 1px solid #dde6f2; }
.wrd-preferences button { background: white; color: #132744; border: 1px solid #d6e1ef;
  border-radius: 6px; box-shadow: none; text-shadow: none; padding: 0 10px; min-height: 33px; }
.wrd-preferences button:hover, .wrd-preferences button:focus { border-color: #1e60cb; }
.wrd-preferences button:active { background: #e0edfe; }
.wrd-preferences button:disabled { opacity: 0.65; }
.wrd-preferences .apply { background: #1e60cb; border-color: #1e60cb; }
.wrd-preferences .apply:disabled { opacity: 0.52; }
.wrd-preferences .apply label { color: white; font-weight: 600; }
.wrd-preferences switch { min-width: 36px; min-height: 20px; border-radius: 12px;
  background: #8497ae; border: 1px solid transparent; }
.wrd-preferences switch:checked { background: #1e60cb; }
.wrd-preferences switch:disabled { background: #d2dbe7; }
.wrd-preferences switch slider { min-width: 16px; min-height: 16px; margin: 2px;
  border-radius: 50%; background: white; box-shadow: none; border: none; }
.wrd-preferences switch image { color: transparent; }
)CSS",
                                    -1, nullptr);
    gtk_style_context_add_provider_for_screen(
        screen, GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    g_object_set_data(G_OBJECT(screen), "wrd-preferences-css",
                      GINT_TO_POINTER(1));
  }
  gtk_style_context_add_class(gtk_widget_get_style_context(window),
                              "wrd-preferences");
}

GtkWidget* Pack(GtkWidget* parent,
                GtkWidget* child,
                const char* style = nullptr,
                bool expand = false) {
  if (style) {
    gtk_style_context_add_class(gtk_widget_get_style_context(child), style);
  }
  gtk_box_pack_start(GTK_BOX(parent), child, expand, TRUE, 0);
  return child;
}
GtkWidget* Label(GtkWidget* parent,
                 const char* text,
                 const char* style = nullptr,
                 bool wrap = false) {
  auto* label = Pack(parent, gtk_label_new(text), style);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  if (wrap) {
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 38);
  }
  return label;
}

// Draw in logical units. The list rows retain GTK's keyboard and ATK behavior.
gboolean DrawIcon(GtkWidget* area, cairo_t* cr, gpointer data) {
  GdkRGBA ink{};
  auto* context = gtk_widget_get_style_context(area);
  gtk_style_context_get_color(context, gtk_style_context_get_state(context),
                              &ink);
  gdk_cairo_set_source_rgba(cr, &ink);
  cairo_translate(cr, (gtk_widget_get_allocated_width(area) - 20) / 2.,
                  (gtk_widget_get_allocated_height(area) - 20) / 2.);
  cairo_set_line_width(cr, 1.45);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  auto start = [&](double x, double y) { cairo_move_to(cr, x, y); };
  auto to = [&](double x, double y) { cairo_line_to(cr, x, y); };
  switch (GPOINTER_TO_INT(data)) {
    case 0:
      for (int y : {5, 10, 15}) {
        int x = y == 10 ? 13 : 7;
        start(3, y);
        to(x - 1.8, y);
        start(x + 1.8, y);
        to(17, y);
        cairo_new_sub_path(cr);
        cairo_arc(cr, x, y, 1.8, 0, 2 * G_PI);
      }
      break;
    case 1:
      cairo_rectangle(cr, 2, 3, 16, 12);
      start(5, 11);
      to(8, 8);
      to(11, 11);
      to(13, 9);
      to(15, 11);
      start(10, 15);
      to(10, 18);
      start(6, 18);
      to(14, 18);
      break;
    case 2:
      start(10, 2);
      to(17, 5);
      to(17, 9);
      cairo_curve_to(cr, 17, 14, 13, 17, 10, 18);
      cairo_curve_to(cr, 7, 17, 3, 14, 3, 9);
      to(3, 5);
      cairo_close_path(cr);
      start(7, 10);
      to(9, 12);
      to(13, 8);
      break;
    default:
      if (GPOINTER_TO_INT(data) == 4) {
        cairo_set_source_rgb(cr, .12, .37, .8);
        cairo_rectangle(cr, 0, 1, 20, 14);
        start(10, 15);
        to(10, 18);
        start(6, 18);
        to(14, 18);
        cairo_translate(cr, 2, 0);
        cairo_scale(cr, .8, .8);
      }
      start(4, 7);
      to(16, 7);
      to(13, 4);
      start(16, 13);
      to(4, 13);
      to(7, 16);
      break;
  }
  cairo_stroke(cr);
  return FALSE;
}

void AddIcon(GtkWidget* parent, int index) {
  auto* icon = Pack(parent, gtk_drawing_area_new());
  gtk_widget_set_size_request(icon, index == 4 ? 24 : 20, 22);
  g_signal_connect(icon, "draw", G_CALLBACK(DrawIcon), GINT_TO_POINTER(index));
}

struct SettingsWindow {
  prefs::Editor editor;
  GtkWidget* dialog;
  GtkWidget* sheet;
  GtkWidget* hint;
  GtkWidget* apply;
  GtkWidget* scroll;
  std::vector<prefs::Row> live;
  guint tick = 0;
  bool failed = false;

  bool Live() const { return editor.page == prefs::kLivePage; }
  void Update() {
    const bool dirty = editor.dirty();
    std::string message = (!Live() && (!editor.writable() || failed))
                              ? editor.Hint()
                              : Tr(dirty ? Id::kPrefDraft : Id::kPrefLocal);
    gtk_label_set_text(GTK_LABEL(hint), message.c_str());
    gtk_widget_set_sensitive(apply, dirty && editor.writable() && !Live());
  }

  void Change(GtkWidget* widget) {
    auto& row = *static_cast<prefs::Row*>(
        g_object_get_data(G_OBJECT(widget), "wrd-pref"));
    if (!row.enabled) {
      return;
    }
    if (row.choices.empty()) {
      auto* parent = gtk_window_get_transient_for(GTK_WINDOW(dialog));
      editor.Choose(row, 0);
      if (parent) {
        gtk_window_present(parent);
      }
      if (!editor.dirty()) {
        gtk_widget_destroy(dialog);
      }
      return;
    }
    int selection = GTK_IS_SWITCH(widget)
                        ? gtk_switch_get_active(GTK_SWITCH(widget))
                        : gtk_combo_box_get_active(GTK_COMBO_BOX(widget));
    if (selection < 0) {
      return;
    }
    editor.Choose(row, selection);
    if (!Live()) {
      row.selected = selection;
      auto* note = GTK_LABEL(g_object_get_data(G_OBJECT(widget), "wrd-note"));
      if (note) {
        gtk_label_set_text(note, Tr(prefs::Detail(row)));
      }
    }
    Update();
  }

  void Fill() {
    auto* children = gtk_container_get_children(GTK_CONTAINER(sheet));
    for (auto* it = children; it; it = it->next) {
      gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(children);
    auto rows = prefs::DisplayRows(editor);
    if (Live()) {
      live = rows;
    }
    Label(sheet, Tr(prefs::kPages.at(editor.page)), "heading");
    constexpr std::array intro{Id::kPrefAccount, Id::kPrefNext,
                               Id::kPrefPrivacyNote};
    auto* subtitle =
        Label(sheet, Live() ? editor.Hint().c_str() : Tr(intro.at(editor.page)),
              "detail", true);
    gtk_widget_set_margin_top(subtitle, 4);
    gtk_widget_set_margin_bottom(subtitle, 7);
    for (const auto& row : rows) {
      auto* field =
          Pack(sheet, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14), "field");
      gtk_widget_set_size_request(field, -1, 74);
      auto* copy =
          Pack(field, gtk_box_new(GTK_ORIENTATION_VERTICAL, 5), nullptr, true);
      gtk_widget_set_valign(copy, GTK_ALIGN_CENTER);
      Label(copy, Tr(prefs::DisplayTitle(row)), "title", true);
      auto detail = prefs::Detail(row);
      auto* note = detail == Id::kEmpty
                       ? nullptr
                       : Label(copy, Tr(detail), "detail", true);
      GtkWidget* control = nullptr;
      if (prefs::IsToggle(row)) {
        control = gtk_switch_new();
        gtk_switch_set_active(GTK_SWITCH(control), row.selected != 0);
      } else if (row.choices.empty()) {
        control = gtk_button_new_with_label(
            Tr(row.selected ? Id::kPrefGoOn : Id::kPrefGoOff));
      } else if (row.field == prefs::kCount && !row.enabled) {
        auto* value =
            Label(field, row.choices.at(row.selected).c_str(), "detail", true);
        gtk_label_set_max_width_chars(GTK_LABEL(value), 22);
        gtk_label_set_xalign(GTK_LABEL(value), 1);
        continue;
      } else {
        control = gtk_combo_box_text_new();
        for (const auto& item : row.choices) {
          gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(control),
                                         item.c_str());
        }
        gtk_combo_box_set_active(GTK_COMBO_BOX(control), row.selected);
      }
      atk_object_set_name(gtk_widget_get_accessible(control), Tr(row.title));
      gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
      if (!GTK_IS_SWITCH(control)) {
        gtk_widget_set_size_request(control, Live() ? 190 : 156, 35);
      }
      gtk_widget_set_sensitive(control, row.enabled);
      Pack(field, control);
      g_object_set_data_full(
          G_OBJECT(control), "wrd-pref", new prefs::Row(row),
          [](gpointer p) { delete static_cast<prefs::Row*>(p); });
      g_object_set_data(G_OBJECT(control), "wrd-note", note);
      if (GTK_IS_SWITCH(control)) {
        g_signal_connect(
            control, "notify::active",
            G_CALLBACK(+[](GtkWidget* w, GParamSpec*, SettingsWindow* self) {
              self->Change(w);
            }),
            this);
      } else {
        g_signal_connect(control, row.choices.empty() ? "clicked" : "changed",
                         G_CALLBACK(+[](GtkWidget* w, SettingsWindow* self) {
                           self->Change(w);
                         }),
                         this);
      }
    }
    gtk_widget_show_all(sheet);
    Update();
  }

  void Refresh() {
    if (editor.CheckWritable() ||
        (Live() && live != prefs::DisplayRows(editor))) {
      Fill();
    }
  }
};
}  // namespace

void ShowGtkSettings(GtkWindow* owner) {
  if (auto* current = g_object_get_data(G_OBJECT(owner), "wrd-settings")) {
    gtk_window_present(GTK_WINDOW(current));
    return;
  }
  auto* state = new SettingsWindow;
  auto* dialog = state->dialog = gtk_dialog_new();
  gtk_window_set_title(GTK_WINDOW(dialog), Tr(Id::kSettings));
  gtk_window_set_transient_for(GTK_WINDOW(dialog), owner);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), TRUE);
  gtk_window_set_default_size(GTK_WINDOW(dialog), 712, 500);
  auto* root = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
  ApplyStyle(root);
  gtk_container_set_border_width(GTK_CONTAINER(root), 0);
  gtk_box_set_spacing(GTK_BOX(root), 0);
  auto* header =
      Pack(root, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), "brand");
  gtk_widget_set_size_request(header, -1, 53);
  AddIcon(header, 4);
  Label(header, "wRemoteDesktop");
  auto* line = Pack(header, gtk_separator_new(GTK_ORIENTATION_VERTICAL));
  gtk_widget_set_valign(line, GTK_ALIGN_CENTER);
  gtk_widget_set_size_request(line, -1, 16);
  Label(header, Tr(Id::kSettings));
  auto* middle =
      Pack(root, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), nullptr, true);
  auto* rail = Pack(middle, gtk_list_box_new(), "rail");
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(rail), GTK_SELECTION_BROWSE);
  // Treat the sidebar as one tab stop. GTK still handles arrow keys and
  // focuses the selected row when returning from the editor or footer.
  g_signal_connect(
      rail, "focus",
      G_CALLBACK(+[](GtkWidget* list, GtkDirectionType direction,
                     gpointer) -> gboolean {
        if ((direction == GTK_DIR_TAB_FORWARD ||
             direction == GTK_DIR_TAB_BACKWARD) &&
            gtk_container_get_focus_child(GTK_CONTAINER(list))) {
          g_signal_stop_emission_by_name(list, "focus");
        }
        return FALSE;
      }),
      nullptr);
  gtk_widget_set_size_request(rail, 154, -1);
  for (size_t i = 0; i < prefs::kPages.size(); ++i) {
    auto* item = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_size_request(item, -1, 44);
    AddIcon(item, i);
    Label(item, Tr(prefs::kPages.at(i)));
    gtk_list_box_insert(GTK_LIST_BOX(rail), item, -1);
    atk_object_set_name(gtk_widget_get_accessible(gtk_widget_get_parent(item)),
                        Tr(prefs::kPages.at(i)));
  }
  auto* scroll = state->scroll =
      Pack(middle, gtk_scrolled_window_new(nullptr, nullptr), nullptr, true);
  gtk_widget_set_can_focus(scroll, FALSE);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  auto* sheet = state->sheet = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(sheet), "sheet");
  gtk_container_add(GTK_CONTAINER(scroll), sheet);
  auto* footer =
      Pack(root, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10), "footer");
  auto* hint = state->hint = Label(footer, "", "detail", true);
  gtk_widget_set_hexpand(hint, TRUE);
  auto* cancel = Pack(footer, gtk_button_new_with_label(Tr(Id::kCancel)));
  auto* apply = state->apply =
      Pack(footer, gtk_button_new_with_label(Tr(Id::kPrefApply)), "apply");
  gtk_widget_set_size_request(cancel, 74, 36);
  gtk_widget_set_size_request(apply, 74, 36);
  for (auto* button : {cancel, apply}) {
    g_signal_connect(
        button, "clicked", G_CALLBACK(+[](GtkWidget* w, SettingsWindow* self) {
          gtk_dialog_response(
              GTK_DIALOG(self->dialog),
              w == self->apply ? GTK_RESPONSE_ACCEPT : GTK_RESPONSE_CANCEL);
        }),
        state);
  }
  gtk_list_box_select_row(GTK_LIST_BOX(rail),
                          gtk_list_box_get_row_at_index(GTK_LIST_BOX(rail), 0));
  g_signal_connect(
      rail, "row-selected",
      G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, SettingsWindow* self) {
        if (!row) {
          return;
        }
        self->editor.page = gtk_list_box_row_get_index(row);
        self->Fill();
        gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(
                                     GTK_SCROLLED_WINDOW(self->scroll)),
                                 0);
      }),
      state);
  g_object_set_data(G_OBJECT(owner), "wrd-settings", dialog);
  g_signal_connect(
      dialog, "destroy",
      G_CALLBACK(+[](GtkWidget* dialog, SettingsWindow* state) {
        if (auto* parent = gtk_window_get_transient_for(GTK_WINDOW(dialog))) {
          g_object_set_data(G_OBJECT(parent), "wrd-settings", nullptr);
        }
        if (state->tick) {
          g_source_remove(state->tick);
        }
        delete state;
      }),
      state);
  g_signal_connect(
      dialog, "response",
      G_CALLBACK(+[](GtkDialog* dialog, int response, SettingsWindow* state) {
        if (response == GTK_RESPONSE_ACCEPT && !state->editor.SaveDraft()) {
          state->failed = true;
          state->Update();
          return;
        }
        if (response == GTK_RESPONSE_DELETE_EVENT && state->editor.dirty()) {
          auto* confirm = gtk_message_dialog_new(
              GTK_WINDOW(dialog), GTK_DIALOG_DESTROY_WITH_PARENT,
              GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, " ");
          g_object_set(confirm, "text", Tr(Id::kPrefDiscard), nullptr);
          gtk_dialog_add_buttons(GTK_DIALOG(confirm), Tr(Id::kCancel),
                                 GTK_RESPONSE_CANCEL, Tr(Id::kCloseWindow),
                                 GTK_RESPONSE_ACCEPT, nullptr);
          g_signal_connect(confirm, "response",
                           G_CALLBACK(+[](GtkDialog* child, int response,
                                          GtkDialog* parent) {
                             gtk_widget_destroy(GTK_WIDGET(child));
                             if (response == GTK_RESPONSE_ACCEPT) {
                               gtk_widget_destroy(GTK_WIDGET(parent));
                             }
                           }),
                           dialog);
          gtk_window_set_modal(GTK_WINDOW(confirm), TRUE);
          gtk_widget_show(confirm);
          return;
        }
        gtk_widget_destroy(GTK_WIDGET(dialog));
      }),
      state);
  g_signal_connect(
      dialog, "key-press-event",
      G_CALLBACK(
          +[](GtkWidget* window, GdkEventKey* event, gpointer) -> gboolean {
            if (event->keyval != GDK_KEY_Escape) {
              return FALSE;
            }
            gtk_dialog_response(GTK_DIALOG(window), GTK_RESPONSE_CANCEL);
            return TRUE;
          }),
      nullptr);
  g_signal_connect(dialog, "delete-event",
                   G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer) -> gboolean {
                     return TRUE;
                   }),
                   nullptr);
  state->Fill();
  state->tick = g_timeout_add(
      600,
      [](gpointer ptr) -> gboolean {
        static_cast<SettingsWindow*>(ptr)->Refresh();
        return G_SOURCE_CONTINUE;
      },
      state);
  gtk_widget_show_all(dialog);
  gtk_window_present(GTK_WINDOW(dialog));
}
}  // namespace remote_desktop::support
