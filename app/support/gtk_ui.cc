#include <memory>

#include "base/memory/raw_ptr.h"
#include "remote_desktop/app/l10n/gtk_language.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/support/ui.h"
#include "remote_desktop/shared/linux/assist_icon.h"

namespace remote_desktop::support {
namespace {
using l10n::Id;
using l10n::Tr;
struct Window {
  Page page;
  int selected = 0;
  Id status_message = Id::kOfflineAvailable;
  std::array<GtkWidget*, 3> nav{};
  std::array<std::array<GtkWidget*, 3>, 9> facts{};
  GtkWidget *headline = nullptr, *duration = nullptr, *note = nullptr,
            *header = nullptr, *files = nullptr, *expander = nullptr;
  raw_ptr<GtkWidget> window = nullptr, text = nullptr, search = nullptr,
                     combo = nullptr;
  raw_ptr<GtkWidget> session = nullptr, events = nullptr, save = nullptr,
                     status = nullptr;
  raw_ptr<GtkWidget> picker = nullptr, scroll = nullptr;
  diagnostics::Snapshot snapshot = diagnostics::Read();
  diagnostics::Bundle bundle;
  std::unique_ptr<ExportJob> job;
  guint timer = 0, resize_timer = 0;
  std::string content;
  void QueueResize() {
    if (resize_timer) {
      g_source_remove(resize_timer);
    }
    resize_timer = g_timeout_add(
        50,
        [](gpointer p) -> gboolean {
          auto* w = static_cast<Window*>(p);
          w->resize_timer = 0;
          const bool expanded = w->expander && gtk_expander_get_expanded(
                                                   GTK_EXPANDER(w->expander));
          int width;
          int height;
          gtk_window_get_size(GTK_WINDOW(w->window.get()), &width, &height);
          // Let GTK measure the compact view after translated labels have
          // settled. The expanded view reserves space for the scrollable
          // details.
          gtk_window_resize(GTK_WINDOW(w->window.get()), width,
                            w->page == Page::kLicenses     ? 570
                            : !expanded                    ? 1
                            : w->page == Page::kConnection ? 780
                                                           : 700);
          return G_SOURCE_REMOVE;
        },
        this);
  }
  void Status(Id id) {
    status_message = id;
    gtk_label_set_text(GTK_LABEL(status.get()), Tr(id));
  }
  void Refresh() {
    if (page != Page::kConnection) {
      Status(status_message);
    }
    gtk_window_set_title(GTK_WINDOW(window.get()), PageTitle(page).c_str());
    if (header) {
      gtk_header_bar_set_title(GTK_HEADER_BAR(header), PageTitle(page).c_str());
    }
    if (page == Page::kConnection) {
      auto view = PresentConnection(diagnostics::Read());
      gtk_label_set_text(GTK_LABEL(headline), view.state.c_str());
      gtk_label_set_text(GTK_LABEL(duration), view.duration.c_str());
      gtk_label_set_text(GTK_LABEL(note), view.note.c_str());
      for (size_t i = 0; i < facts.size(); ++i) {
        const auto& fact = i < 4 ? view.network[i] : view.video[i - 4];
        gtk_label_set_text(GTK_LABEL(facts[i][0]), fact.label.c_str());
        gtk_label_set_text(GTK_LABEL(facts[i][1]), fact.value.c_str());
        gtk_label_set_text(GTK_LABEL(facts[i][2]), fact.detail.c_str());
        gtk_widget_set_visible(facts[i][2], !fact.detail.empty());
      }
    }
    std::string next;
    if (page == Page::kConnection) {
      next = ConnectionText(diagnostics::Read());
    }
    if (page == Page::kLicenses) {
      next = NoticeText(selected);
      gtk_label_set_text(GTK_LABEL(headline), LicenseHeading(selected).c_str());
      for (int i = 0; i < 3; ++i) {
        auto* style = gtk_widget_get_style_context(nav[i]);
        if (i == selected) {
          gtk_style_context_add_class(style, "selected");
        } else {
          gtk_style_context_remove_class(style, "selected");
        }
      }
    }
    if (page == Page::kDiagnostics) {
      bundle = diagnostics::MakeBundle(
          snapshot,
          gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(session.get())),
          gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(events.get())));
      next = bundle.Preview();
      std::string names;
      for (const auto& item : bundle.files) {
        if (!names.empty()) {
          names += "   ";
        }
        names += item.first;
      }
      if (files) {
        gtk_label_set_text(GTK_LABEL(files), names.c_str());
      }
    }
    if (next != content) {
      content = std::move(next);
      auto* adjustment = gtk_scrolled_window_get_vadjustment(
          GTK_SCROLLED_WINDOW(scroll.get()));
      double position = gtk_adjustment_get_value(adjustment);
      gtk_text_buffer_set_text(
          gtk_text_view_get_buffer(GTK_TEXT_VIEW(text.get())), content.c_str(),
          -1);
      gtk_adjustment_set_value(adjustment, position);
    }
    if (job && job->ready()) {
      Status(job->result() ? Id::kArchiveSaved : Id::kArchiveFailed);
      job.reset();
      gtk_widget_set_sensitive(save, TRUE);
      if (session) {
        gtk_widget_set_sensitive(session, snapshot.has_session);
      }
      if (events) {
        gtk_widget_set_sensitive(events, TRUE);
      }
    }
  }
};
GtkWidget* Button(GtkWidget* row, Id label, GCallback callback, gpointer data) {
  auto* button = gtk_button_new_with_label(Tr(label));
  gtk_box_pack_start(GTK_BOX(row), button, FALSE, FALSE, 0);
  if (callback) {
    g_signal_connect(button, "clicked", callback, data);
  }
  l10n::WatchGtkLanguage(button, [button, label] {
    gtk_button_set_label(GTK_BUTTON(button), Tr(label));
  });
  return button;
}
void OpenUrl(GtkWidget* owner, const char* url) {
  gtk_show_uri_on_window(GTK_WINDOW(owner), url, GDK_CURRENT_TIME, nullptr);
}
void ShowGtkAbout(GtkWindow* owner) {
  auto* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_transient_for(GTK_WINDOW(window), owner);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(window), TRUE);
  gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
  gtk_widget_set_name(window, "wrd-about");
  SetAssistWindowIcon(GTK_WINDOW(window));
  auto* css = gtk_css_provider_new();
  gtk_css_provider_load_from_data(css, R"(
    #wrd-about { background: #ffffff; color: #213c3e; font-size: 13px; }
    #wrd-about headerbar { background: #f4f8f7; box-shadow: none; border-bottom: 1px solid #dce5e3; }
    #wrd-about .brand { font-size: 22px; font-weight: 500; }
    #wrd-about .muted { color: #627679; font-size: 12px; }
    #wrd-about .version { color: #126066; font-size: 14px; }
    #wrd-about button { background: transparent; background-image: none; box-shadow: none; text-shadow: none; border: 0; border-radius: 6px; color: #126066; padding: 0; min-height: 24px; }
    #wrd-about button:hover { background: #e9f2f0; }
    #wrd-about .license-entry { background: #f4f8f7; border: 1px solid #dce5e3; color: #213c3e; padding: 0 12px; min-height: 46px; }
    #wrd-about .license-entry:hover { background: #e9f2f0; }
    #wrd-about .footer { border-top: 1px solid #dce5e3; padding: 12px 20px; }
    #wrd-about .primary { background: #126066; color: #ffffff; padding: 0 16px; min-height: 34px; }
    #wrd-about .primary:hover { background: #0d4e53; }
    #wrd-about button:focus { outline: 1px solid #126066; outline-offset: 2px; }
  )",
                                  -1, nullptr);
  auto style = [css](GtkWidget* widget, const char* name) {
    auto* context = gtk_widget_get_style_context(widget);
    gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(css),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    if (name) {
      gtk_style_context_add_class(context, name);
    }
  };
  style(window, nullptr);
  auto* header = gtk_header_bar_new();
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
  gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(header), ":close");
  gtk_window_set_titlebar(GTK_WINDOW(window), header);
  style(header, nullptr);
  auto* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(window), outer);
  auto* main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_margin_start(main, 28);
  gtk_widget_set_margin_end(main, 28);
  gtk_widget_set_margin_top(main, 24);
  gtk_widget_set_margin_bottom(main, 20);
  // Width is the content width, excluding the main area's margins.
  gtk_widget_set_size_request(main, 424, -1);
  gtk_box_pack_start(GTK_BOX(outer), main, TRUE, TRUE, 0);
  auto label = [&](GtkWidget* box, const char* text, const char* name) {
    auto* value = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(value), 0);
    style(value, name);
    gtk_box_pack_start(GTK_BOX(box), value, FALSE, FALSE, 0);
    return value;
  };
  auto watch = [](GtkWidget* value, Id id) {
    l10n::WatchGtkLanguage(
        value, [value, id] { gtk_label_set_text(GTK_LABEL(value), Tr(id)); });
  };
  auto button = [&](GtkWidget* box, Id id, const char* name, const char* symbol,
                    GCallback action) {
    auto* b = gtk_button_new();
    auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_add(GTK_CONTAINER(b), row);
    if (symbol) {
      auto* image = gtk_image_new_from_icon_name(symbol, GTK_ICON_SIZE_MENU);
      gtk_box_pack_start(GTK_BOX(row), image, FALSE, FALSE, 0);
    }
    auto* title = label(row, Tr(id), nullptr);
    watch(title, id);
    style(b, name);
    gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
    g_signal_connect(b, "clicked", action, window);
    return b;
  };
  auto* brand = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
  gtk_box_pack_start(GTK_BOX(main), brand, FALSE, FALSE, 0);
  gtk_widget_set_margin_bottom(brand, 22);
  if (auto* icon = CreateAssistIcon()) {
    auto* scaled = gdk_pixbuf_scale_simple(icon, 56, 56, GDK_INTERP_BILINEAR);
    gtk_box_pack_start(GTK_BOX(brand), gtk_image_new_from_pixbuf(scaled), FALSE,
                       FALSE, 0);
    g_object_unref(scaled);
    g_object_unref(icon);
  }
  auto* identity = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  gtk_widget_set_valign(identity, GTK_ALIGN_CENTER);
  gtk_box_pack_start(GTK_BOX(brand), identity, TRUE, TRUE, 0);
  label(identity, "wRemoteDesktop", "brand");
  watch(label(identity, Tr(Id::kAboutTagline), "muted"), Id::kAboutTagline);
  auto* version = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_pack_start(GTK_BOX(main), version, FALSE, FALSE, 0);
  label(version, AboutVersion().c_str(), "version");
  auto* platform = label(version, AboutPlatform().c_str(), "muted");
  l10n::WatchGtkLanguage(platform, [platform] {
    gtk_label_set_text(GTK_LABEL(platform), AboutPlatform().c_str());
  });
  auto* copy = button(
      main, Id::kCopyVersion, nullptr, "edit-copy-symbolic",
      G_CALLBACK(+[](GtkButton*, GtkWidget*) {
        gtk_clipboard_set_text(
            gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
            diagnostics::VersionInfo(diagnostics::Read().host).c_str(), -1);
      }));
  gtk_widget_set_halign(copy, GTK_ALIGN_START);
  gtk_widget_set_margin_top(copy, 5);
  gtk_widget_set_margin_bottom(copy, 19);
  auto* copyright = label(main, "© 2026 wingerZYM", nullptr);
  gtk_widget_set_margin_bottom(copyright, 5);
  watch(label(main, Tr(Id::kLicenseSummary), "muted"), Id::kLicenseSummary);
  auto* licenses =
      button(main, Id::kOpenSource, "license-entry", "text-x-generic-symbolic",
             G_CALLBACK(+[](GtkButton*, GtkWidget* w) {
               ShowGtkWindow(GTK_WINDOW(w), Page::kLicenses);
             }));
  gtk_widget_set_margin_top(licenses, 20);
  gtk_widget_set_margin_bottom(licenses, 14);
  auto* arrow =
      gtk_image_new_from_icon_name("go-next-symbolic", GTK_ICON_SIZE_MENU);
  gtk_box_pack_end(GTK_BOX(gtk_bin_get_child(GTK_BIN(licenses))), arrow, FALSE,
                   FALSE, 0);
  auto* links = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 20);
  gtk_box_pack_start(GTK_BOX(main), links, FALSE, FALSE, 0);
  for (auto id : {Id::kProjectHome, Id::kReleases}) {
    auto* b = button(links, id, nullptr, nullptr,
                     id == Id::kProjectHome
                         ? G_CALLBACK(+[](GtkButton*, GtkWidget* w) {
                             OpenUrl(w, ProjectUrl());
                           })
                         : G_CALLBACK(+[](GtkButton*, GtkWidget* w) {
                             OpenUrl(w, ReleasesUrl());
                           }));
    label(gtk_bin_get_child(GTK_BIN(b)), "↗", nullptr);
  }
  auto* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  style(footer, "footer");
  gtk_box_pack_start(GTK_BOX(outer), footer, FALSE, FALSE, 0);
  auto* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(footer), spacer, TRUE, TRUE, 0);
  auto* close = button(footer, Id::kCloseWindow, "primary", nullptr,
                       G_CALLBACK(+[](GtkButton*, GtkWidget* w) {
                         gtk_window_close(GTK_WINDOW(w));
                       }));
  l10n::WatchGtkLanguage(window, [window, header] {
    gtk_window_set_title(GTK_WINDOW(window), Tr(Id::kAboutApp));
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), Tr(Id::kAboutApp));
  });
  gtk_window_set_title(GTK_WINDOW(window), Tr(Id::kAboutApp));
  gtk_header_bar_set_title(GTK_HEADER_BAR(header), Tr(Id::kAboutApp));
  g_object_unref(css);
  gtk_widget_show_all(window);
  gtk_widget_grab_focus(close);
  gtk_window_present(GTK_WINDOW(window));
}

void FindText(Window* self) {
  const char* term = gtk_entry_get_text(GTK_ENTRY(self->search.get()));
  if (!*term) {
    return;
  }
  auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(self->text.get()));
  GtkTextIter start, begin, end;
  gtk_text_buffer_get_iter_at_mark(buffer, &start,
                                   gtk_text_buffer_get_insert(buffer));
  bool found = gtk_text_iter_forward_search(
      &start, term, GTK_TEXT_SEARCH_CASE_INSENSITIVE, &begin, &end, nullptr);
  if (!found) {
    gtk_text_buffer_get_start_iter(buffer, &start);
    found = gtk_text_iter_forward_search(
        &start, term, GTK_TEXT_SEARCH_CASE_INSENSITIVE, &begin, &end, nullptr);
  }
  if (found) {
    gtk_text_buffer_select_range(buffer, &end, &begin);
    gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->text.get()), &begin, 0.1,
                                 FALSE, 0, 0);
  }
  self->Status(found ? Id::kSearchMatch : Id::kNoSearchMatch);
}
void Save(GtkButton*, Window* self) {
  if (self->job) {
    return;
  }
  l10n::ReloadLanguageForPrompt();
  auto* picker = gtk_file_chooser_dialog_new(
      Tr(self->page == Page::kLicenses ? Id::kExportNotices
                                       : Id::kSaveDiagnostics),
      GTK_WINDOW(self->window.get()), GTK_FILE_CHOOSER_ACTION_SAVE,
      Tr(Id::kCancel), GTK_RESPONSE_CANCEL, Tr(Id::kSaveArchive),
      GTK_RESPONSE_ACCEPT, nullptr);
  self->picker = picker;
  g_signal_connect(
      picker, "destroy",
      G_CALLBACK(+[](GtkWidget*, Window* owner) { owner->picker = nullptr; }),
      self);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(picker), TRUE);
  gtk_window_set_modal(GTK_WINDOW(picker), TRUE);
  gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(picker),
                                                 TRUE);
  gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(picker),
                                    self->page == Page::kLicenses
                                        ? "wRD-licenses.zip"
                                        : "wRD-diagnostics.zip");
  // Freeze the data before the picker opens. Connection updates cannot change
  // the preview underneath a pending export.
  if (self->page == Page::kConnection) {
    self->snapshot = diagnostics::Read();
    self->bundle = diagnostics::MakeBundle(self->snapshot, true, true);
  } else if (self->page == Page::kLicenses) {
    self->bundle = LicenseBundle();
  }
  gtk_widget_set_sensitive(self->save, FALSE);
  if (self->session) {
    gtk_widget_set_sensitive(self->session, FALSE);
  }
  if (self->events) {
    gtk_widget_set_sensitive(self->events, FALSE);
  }
  g_signal_connect(
      picker, "response",
      G_CALLBACK(+[](GtkDialog* dialog, gint response, Window* self) {
        if (response == GTK_RESPONSE_ACCEPT) {
          gchar* name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
          if (name) {
            self->job =
                std::make_unique<ExportJob>(self->bundle, base::FilePath(name));
            self->Status(Id::kSavingArchive);
            g_free(name);
          }
        }
        gtk_widget_set_sensitive(self->save, !self->job);
        if (!self->job) {
          if (self->session) {
            gtk_widget_set_sensitive(self->session, self->snapshot.has_session);
          }
          if (self->events) {
            gtk_widget_set_sensitive(self->events, TRUE);
          }
        }
        gtk_widget_destroy(GTK_WIDGET(dialog));
      }),
      self);
  gtk_widget_show(picker);
}
}  // namespace

void ShowGtkWindow(GtkWindow* owner, Page page) {
  l10n::ReloadLanguageForPrompt();
  if (page == Page::kAbout) {
    ShowGtkAbout(owner);
    return;
  }
  auto* self = new Window{page};
  self->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_transient_for(GTK_WINDOW(self->window.get()), owner);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(self->window.get()), TRUE);
  gtk_widget_set_name(self->window, "wrd-support");
  gtk_window_set_default_size(GTK_WINDOW(self->window.get()),
                              page == Page::kLicenses ? 680 : 560,
                              page == Page::kLicenses     ? 570
                              : page == Page::kConnection ? 560
                                                          : 470);
  // These two compact dialogs grow when details are expanded. The notice
  // reader remains freely resizable for long documents.
  gtk_window_set_resizable(GTK_WINDOW(self->window.get()),
                           page == Page::kLicenses);
  SetAssistWindowIcon(GTK_WINDOW(self->window.get()));
  auto* header = gtk_header_bar_new();
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
  gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(header), ":close");
  gtk_window_set_titlebar(GTK_WINDOW(self->window.get()), header);
  self->header = header;
  auto* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(self->window.get()), root);
  auto* body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(root), body, TRUE, TRUE, 0);
  auto add_class = [](GtkWidget* w, const char* name) {
    gtk_style_context_add_class(gtk_widget_get_style_context(w), name);
  };
  auto label = [&](GtkWidget* box, const std::string& text,
                   const char* style = nullptr) {
    auto* w = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(w), 0);
    gtk_label_set_line_wrap(GTK_LABEL(w), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(w), 64);
    gtk_label_set_line_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(w), TRUE);
    gtk_widget_set_can_focus(w, FALSE);
    if (style) {
      add_class(w, style);
    }
    if (box) {
      gtk_box_pack_start(GTK_BOX(box), w, FALSE, FALSE, 0);
    }
    return w;
  };
  auto localized = [&](GtkWidget* box, Id id, const char* style = nullptr) {
    auto* w = label(box, Tr(id), style);
    l10n::WatchGtkLanguage(
        w, [w, id] { gtk_label_set_text(GTK_LABEL(w), Tr(id)); });
    return w;
  };
  auto* main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_set_border_width(GTK_CONTAINER(main),
                                 page == Page::kLicenses ? 16 : 24);
  gtk_widget_set_hexpand(main, TRUE);
  if (page == Page::kLicenses) {
    auto* back = gtk_button_new_from_icon_name("go-previous-symbolic",
                                               GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(back, Tr(Id::kBackAbout));
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), back);
    g_signal_connect(back, "clicked", G_CALLBACK(+[](GtkButton*, Window* w) {
                       ShowGtkWindow(GTK_WINDOW(w->window.get()), Page::kAbout);
                     }),
                     self);
    auto* nav = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    add_class(nav, "sidebar");
    gtk_widget_set_size_request(nav, 166, -1);
    gtk_container_set_border_width(GTK_CONTAINER(nav), 8);
    gtk_box_pack_start(GTK_BOX(body), nav, FALSE, FALSE, 0);
    int index = 0;
    for (auto pair : {std::pair{Id::kOwnLicense, Id::kEmpty},
                      {Id::kThirdPartyLicense, Id::kThirdPartyHint},
                      {Id::kRustNav, Id::kRustNavHint}}) {
      auto* b = gtk_button_new();
      add_class(b, "nav");
      auto* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
      gtk_container_add(GTK_CONTAINER(b), col);
      localized(col, pair.first);
      if (pair.second == Id::kEmpty) {
        label(col, "wRemoteDesktop", "small");
      } else {
        localized(col, pair.second, "small");
      }
      self->nav[index] = b;
      g_object_set_data(G_OBJECT(b), "wrd-index", GINT_TO_POINTER(++index));
      gtk_box_pack_start(GTK_BOX(nav), b, FALSE, FALSE, 0);
      g_signal_connect(b, "clicked", G_CALLBACK(+[](GtkButton* b, Window* w) {
                         w->selected = GPOINTER_TO_INT(g_object_get_data(
                                           G_OBJECT(b), "wrd-index")) -
                                       1;
                         w->Refresh();
                       }),
                       self);
    }
  }
  gtk_box_pack_start(GTK_BOX(body), main, TRUE, TRUE, 0);
  if (page == Page::kConnection) {
    auto* heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start(GTK_BOX(main), heading, FALSE, FALSE, 0);
    self->headline = label(nullptr, "", "headline");
    self->duration = label(nullptr, "", "muted");
    gtk_box_pack_start(GTK_BOX(heading), self->headline, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(heading), self->duration, FALSE, FALSE, 0);
    self->note = label(main, "", "muted");
    gtk_widget_set_margin_top(self->note, 4);
    auto facts = [&](int count, int offset) {
      auto* grid = gtk_grid_new();
      gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
      gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
      gtk_widget_set_margin_top(grid, 18);
      gtk_box_pack_start(GTK_BOX(main), grid, FALSE, FALSE, 0);
      for (int i = 0; i < count; ++i) {
        auto* key = label(nullptr, "", "muted");
        gtk_widget_set_size_request(key, 126, -1);
        gtk_widget_set_valign(key, GTK_ALIGN_START);
        auto* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        gtk_widget_set_hexpand(col, TRUE);
        auto* value = label(col, "");
        auto* detail = label(col, "", "small");
        gtk_widget_set_no_show_all(detail, TRUE);
        self->facts[offset + i] = {key, value, detail};
        gtk_grid_attach(GTK_GRID(grid), key, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), col, 1, i, 1, 1);
      }
    };
    facts(4, 0);
    auto* group = localized(main, Id::kVideoAcceleration, "section");
    gtk_widget_set_margin_top(group, 18);
    facts(5, 4);
  } else if (page == Page::kLicenses) {
    self->search = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->search.get()),
                                   Tr(Id::kFindInNotices));
    gtk_box_pack_start(GTK_BOX(main), self->search, FALSE, FALSE, 0);
    g_signal_connect(self->search.get(), "activate",
                     G_CALLBACK(+[](GtkEntry*, Window* w) { FindText(w); }),
                     self);
    self->headline = label(main, "", "reader-title");
    gtk_widget_set_margin_top(self->headline, 16);
    localized(main, Id::kEmbeddedNotices, "muted");
  } else {
    localized(main, Id::kDiagnosticScope, "reader-title");
    localized(main, Id::kDiagnosticLocalOnly, "muted");
    int index = 0;
    for (auto pair : {std::pair{Id::kDiagnosticBasic, Id::kDiagnosticBasicHint},
                      {Id::kIncludeSession, Id::kDiagnosticSessionHint},
                      {Id::kIncludeEvents, Id::kDiagnosticEventsHint}}) {
      auto* b = gtk_check_button_new_with_label(Tr(pair.first));
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), TRUE);
      gtk_widget_set_margin_top(b, 18);
      gtk_box_pack_start(GTK_BOX(main), b, FALSE, FALSE, 0);
      auto* hint = localized(main, pair.second, "muted");
      gtk_widget_set_margin_start(hint, 26);
      l10n::WatchGtkLanguage(b, [b, id = pair.first] {
        gtk_button_set_label(GTK_BUTTON(b), Tr(id));
      });
      if (index == 0) {
        gtk_widget_set_sensitive(b, FALSE);
      } else {
        if (index == 1) {
          self->session = b;
        } else {
          self->events = b;
        }
        g_signal_connect(
            b, "toggled",
            G_CALLBACK(+[](GtkToggleButton*, Window* w) { w->Refresh(); }),
            self);
      }
      ++index;
    }
    gtk_widget_set_sensitive(self->session, self->snapshot.has_session);
    auto* privacy = localized(main, Id::kDiagnosticPrivacyCard, "privacy");
    gtk_widget_set_margin_top(privacy, 22);
  }
  GtkWidget* parent = main;
  if (page != Page::kLicenses) {
    auto id =
        page == Page::kConnection ? Id::kMoreInformation : Id::kPreviewExport;
    auto* expander = gtk_expander_new(Tr(id));
    self->expander = expander;
    gtk_widget_set_margin_top(expander, 18);
    add_class(expander, "disclosure");
    gtk_box_pack_start(GTK_BOX(main), expander, FALSE, FALSE, 0);
    g_signal_connect(expander, "notify::expanded",
                     G_CALLBACK(+[](GObject* object, GParamSpec*, Window* w) {
                       auto* expander = GTK_EXPANDER(object);
                       gtk_widget_set_visible(
                           gtk_bin_get_child(GTK_BIN(expander)),
                           gtk_expander_get_expanded(expander));
                       w->QueueResize();
                     }),
                     self);
    auto* inside = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add(GTK_CONTAINER(expander), inside);
    parent = inside;
    l10n::WatchGtkLanguage(expander, [expander, id] {
      gtk_expander_set_label(GTK_EXPANDER(expander), Tr(id));
    });
    if (page == Page::kDiagnostics) {
      self->files = label(parent, "", "small");
      localized(parent, Id::kPreviewMatches, "muted");
    }
  }
  self->scroll = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->scroll.get()),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  if (page != Page::kLicenses) {
    gtk_widget_set_size_request(self->scroll, -1, 180);
  }
  gtk_widget_set_margin_top(self->scroll, 12);
  self->text = gtk_text_view_new();
  gtk_text_view_set_editable(GTK_TEXT_VIEW(self->text.get()), FALSE);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(self->text.get()),
                              GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(self->text.get()), 4);
  gtk_text_view_set_right_margin(GTK_TEXT_VIEW(self->text.get()), 8);
  add_class(self->text, "reader");
  gtk_container_add(GTK_CONTAINER(self->scroll.get()), self->text);
  gtk_box_pack_start(GTK_BOX(parent), self->scroll, TRUE, TRUE, 0);
  auto* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  add_class(footer, "footer");
  gtk_box_pack_start(GTK_BOX(root), footer, FALSE, FALSE, 0);
  self->status_message =
      page == Page::kDiagnostics ? Id::kDiagnosticLimit : Id::kOfflineAvailable;
  self->status = label(nullptr,
                       page == Page::kLicenses      ? Tr(Id::kOfflineAvailable)
                       : page == Page::kDiagnostics ? Tr(Id::kDiagnosticLimit)
                                                    : "",
                       "muted");
  if (page == Page::kConnection) {
    auto* copy = Button(
        footer, Id::kCopySummary, G_CALLBACK(+[](GtkButton*, Window* w) {
          gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                 w->content.c_str(), -1);
        }),
        self);
    add_class(copy, "link");
  }
  gtk_box_pack_start(GTK_BOX(footer), self->status, TRUE, TRUE, 0);
  if (page == Page::kDiagnostics) {
    Button(footer, Id::kCancel, G_CALLBACK(+[](GtkButton*, Window* w) {
             gtk_widget_destroy(w->window);
           }),
           self);
  }
  self->save =
      Button(footer,
             page == Page::kConnection ? Id::kExportDiagnostics
             : page == Page::kLicenses ? Id::kExportNotices
                                       : Id::kSaveDiagnostics,
             page == Page::kConnection ? G_CALLBACK(+[](GtkButton*, Window* w) {
               ShowGtkWindow(GTK_WINDOW(w->window.get()), Page::kDiagnostics);
             })
                                       : G_CALLBACK(Save),
             self);
  if (page == Page::kDiagnostics) {
    add_class(self->save, "primary");
  } else {
    auto* close =
        Button(footer, Id::kCloseWindow, G_CALLBACK(+[](GtkButton*, Window* w) {
                 gtk_widget_destroy(w->window);
               }),
               self);
    add_class(close, "primary");
  }
  auto* css = gtk_css_provider_new();
  gtk_css_provider_load_from_data(css, R"(
    #wrd-support { background:#fff; color:#213c3e; font-size:13px; }
    #wrd-support headerbar { background:#f4f8f7; box-shadow:none; border-bottom:1px solid #dce5e3; }
    #wrd-support .headline { color:#126066; font-weight:600; font-size:15px; }
    #wrd-support .muted { color:#627679; font-size:12px; }
    #wrd-support .small { color:#627679; font-size:11px; }
    #wrd-support .reader-title { font-weight:500; font-size:15px; margin-bottom:5px; }
    #wrd-support .section { border-top:1px solid #dce5e3; padding-top:16px; color:#627679; font-size:12px; }
    #wrd-support .sidebar { background:#f4f8f7; border-right:1px solid #dce5e3; }
    #wrd-support button { background:#fff; background-image:none; box-shadow:none; text-shadow:none; border:1px solid #dce5e3; border-radius:6px; padding:7px 12px; color:#213c3e; }
    #wrd-support button:hover { background:#e9f2f0; }
    #wrd-support button.nav { border:0; background:transparent; padding:10px; }
    #wrd-support button.nav.selected { background:#e9f2f0; color:#126066; }
    #wrd-support button.primary { background:#126066; color:white; border-color:#126066; }
    #wrd-support button.link { border:0; color:#126066; padding-left:0; }
    #wrd-support .footer { border-top:1px solid #dce5e3; padding:12px 20px; }
    #wrd-support .privacy { background:#f4f8f7; border-radius:6px; padding:12px; color:#627679; font-size:12px; }
    #wrd-support .disclosure { color:#126066; font-size:12px; }
    #wrd-support .reader, #wrd-support .reader text { background:#fff; color:#213c3e; font-size:12px; }
    #wrd-support entry { background:#fff; color:#213c3e; border:1px solid #dce5e3; box-shadow:none; border-radius:5px; }
  )",
                                  -1, nullptr);
  auto apply = [&](auto&& recurse, GtkWidget* w) -> void {
    gtk_style_context_add_provider(gtk_widget_get_style_context(w),
                                   GTK_STYLE_PROVIDER(css),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    if (GTK_IS_CONTAINER(w)) {
      auto* children = gtk_container_get_children(GTK_CONTAINER(w));
      for (auto* p = children; p; p = p->next) {
        recurse(recurse, GTK_WIDGET(p->data));
      }
      g_list_free(children);
    }
  };
  apply(apply, self->window);
  apply(apply, header);
  g_object_unref(css);
  self->Refresh();
  self->timer = g_timeout_add(
      1000,
      [](gpointer p) -> gboolean {
        auto* w = static_cast<Window*>(p);
        if (w->page == Page::kConnection || (w->job && w->job->ready())) {
          w->Refresh();
        }
        return G_SOURCE_CONTINUE;
      },
      self);
  l10n::WatchGtkLanguage(self->window, [self] {
    if (self->search) {
      gtk_entry_set_placeholder_text(GTK_ENTRY(self->search.get()),
                                     Tr(Id::kFindInNotices));
    }
    self->Refresh();
    self->QueueResize();
  });
  g_signal_connect(self->window.get(), "destroy",
                   G_CALLBACK(+[](GtkWidget*, Window* w) {
                     if (w->picker) {
                       g_signal_handlers_disconnect_by_data(w->picker.get(), w);
                       gtk_widget_destroy(w->picker);
                     }
                     g_source_remove(w->timer);
                     if (w->resize_timer) {
                       g_source_remove(w->resize_timer);
                     }
                     delete w;
                   }),
                   self);
  if (self->expander) {
    auto* inside = gtk_bin_get_child(GTK_BIN(self->expander));
    gtk_widget_show_all(inside);
    gtk_widget_hide(inside);
    gtk_widget_set_no_show_all(inside, TRUE);
  }
  gtk_widget_show_all(self->window);
  self->Refresh();
  self->QueueResize();
  gtk_window_present(GTK_WINDOW(self->window.get()));
}

void AppendGtkMenu(GtkMenuShell* menu, GtkWindow* owner) {
  auto* preferences = gtk_menu_item_new_with_label(Tr(Id::kPreferences));
  gtk_menu_shell_append(menu, preferences);
  g_signal_connect_swapped(preferences, "activate", G_CALLBACK(ShowGtkSettings), owner);
  l10n::WatchGtkLanguage(preferences, [preferences] {
    gtk_menu_item_set_label(GTK_MENU_ITEM(preferences), Tr(Id::kPreferences));
  });
  for (auto [command, label] :
       {std::pair{Command::kConnection, Id::kConnectionInfo},
        {Command::kDiagnostics, Id::kExportDiagnostics},
        {Command::kHelp, Id::kHelpDocs},
        {Command::kFeedback, Id::kFeedback},
        {Command::kAbout, Id::kAboutApp},
        {Command::kExit, Id::kQuit}}) {
    if (command == Command::kConnection || command == Command::kHelp ||
        command == Command::kAbout || command == Command::kExit) {
      gtk_menu_shell_append(menu, gtk_separator_menu_item_new());
    }
    auto* item = gtk_menu_item_new_with_label(Tr(label));
    g_object_set_data(G_OBJECT(item), "wrd-command",
                      GINT_TO_POINTER(static_cast<int>(command)));
    gtk_menu_shell_append(menu, item);
    g_signal_connect(
        item, "activate", G_CALLBACK(+[](GtkMenuItem* item, GtkWindow* owner) {
          auto selected = static_cast<Command>(GPOINTER_TO_INT(
              g_object_get_data(G_OBJECT(item), "wrd-command")));
          if (selected == Command::kHelp || selected == Command::kFeedback) {
            OpenUrl(GTK_WIDGET(owner),
                    selected == Command::kHelp ? HelpUrl() : FeedbackUrl());
            return;
          }
          if (selected == Command::kExit) {
            gtk_window_close(owner);
            return;
          }
          ShowGtkWindow(owner, selected == Command::kAbout ? Page::kAbout
                               : selected == Command::kConnection
                                   ? Page::kConnection
                                   : Page::kDiagnostics);
        }),
        owner);
    l10n::WatchGtkLanguage(item, [item, label] {
      gtk_menu_item_set_label(GTK_MENU_ITEM(item), Tr(label));
    });
  }
}
GtkWidget* GtkMenu(GtkWindow* owner) {
  auto* item = gtk_menu_item_new_with_label(Tr(Id::kAppMenu));
  auto* menu = gtk_menu_new();
  AppendGtkMenu(GTK_MENU_SHELL(menu), owner);
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), menu);
  l10n::WatchGtkLanguage(item, [item] {
    gtk_menu_item_set_label(GTK_MENU_ITEM(item), Tr(Id::kAppMenu));
  });
  return item;
}
}  // namespace remote_desktop::support
