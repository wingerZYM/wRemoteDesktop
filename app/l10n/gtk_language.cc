#include "remote_desktop/app/support/ui.h"
#include "remote_desktop/app/l10n/gtk_language.h"

#include <array>
#include <utility>

#include "base/callback_list.h"
#include "base/functional/bind.h"
#include "base/no_destructor.h"

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/linux/assist_icon.h"
#include "remote_desktop/app/linux/launcher_style.h"

namespace remote_desktop::l10n {
namespace {
base::RepeatingClosureList& LocalLanguageChanges() {
  static base::NoDestructor<base::RepeatingClosureList> observers;
  return *observers;
}
struct Watch {
  Language preference;
  Language effective;
  std::function<void()> update;
  base::CallbackListSubscription subscription;
  void Check() {
    if (preference == Preference() && effective == EffectiveLanguage())
      return;
    preference = Preference();
    effective = EffectiveLanguage();
    update();
  }
};
}  // namespace
void WatchGtkLanguage(GtkWidget* owner, std::function<void()> update) {
  auto* watch = new Watch{Preference(), EffectiveLanguage(), std::move(update), {}};
  watch->subscription = LocalLanguageChanges().Add(
      base::BindRepeating(&Watch::Check, base::Unretained(watch)));
  guint timer = g_timeout_add_full(
      G_PRIORITY_DEFAULT, 500,
      [](gpointer data) -> gboolean {
        auto* watch = static_cast<Watch*>(data);
        RefreshLanguage();
        watch->Check();
        return G_SOURCE_CONTINUE;
      },
      watch, [](gpointer data) { delete static_cast<Watch*>(data); });
  g_signal_connect(owner, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer id) {
                     g_source_remove(GPOINTER_TO_UINT(id));
                   }),
                   GUINT_TO_POINTER(timer));
}

void InstallGtkLauncherMenu(GtkWindow* window,
                            GtkWidget* content,
                            Id caption_id,
                            std::function<void()> update) {
  diagnostics::SetRole(caption_id == Id::kHostCaption);
  InstallLauncherStyle(window);
  auto* header = gtk_header_bar_new();
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
  gtk_header_bar_set_has_subtitle(GTK_HEADER_BAR(header), FALSE);
  gtk_header_bar_set_custom_title(GTK_HEADER_BAR(header), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
  auto* identity = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
  if (auto* icon = CreateAssistIcon()) {
    auto* small = gdk_pixbuf_scale_simple(icon, 18, 18, GDK_INTERP_BILINEAR);
    gtk_box_pack_start(GTK_BOX(identity), gtk_image_new_from_pixbuf(small), FALSE, FALSE, 0);
    g_object_unref(small);
    gtk_window_set_icon(window, icon);
    g_object_unref(icon);
  }
  auto* caption = gtk_label_new(nullptr);
  LauncherStyle(caption, "wrd-caption");
  auto* version = gtk_label_new("v" WRD_DISPLAY_VERSION);
  LauncherStyle(version, "wrd-version");
  gtk_box_pack_start(GTK_BOX(identity), caption, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(identity), version, FALSE, FALSE, 0);
  gtk_header_bar_pack_start(GTK_HEADER_BAR(header), identity);
  auto* bar = gtk_menu_bar_new();
  auto* settings = gtk_menu_item_new();
  auto* menu = gtk_menu_new();
  auto* language = gtk_menu_item_new();
  auto* choices = gtk_menu_new();
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(settings), menu);
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(language), choices);
  gtk_menu_shell_append(GTK_MENU_SHELL(bar), settings);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), language);

  support::AppendGtkMenu(GTK_MENU_SHELL(menu), window);
  std::array<GtkWidget*, 3> items;
  GSList* group = nullptr;
  for (size_t i = 0; i < items.size(); ++i) {
    items[i] =
        gtk_radio_menu_item_new_with_label(group, i == 0   ? Tr(Id::kSystem)
                                                  : i == 1 ? "简体中文"
                                                           : "English");
    group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(items[i]));
    g_object_set_data(G_OBJECT(items[i]), "wrd-language",
                      GINT_TO_POINTER(static_cast<int>(i)));
    gtk_menu_shell_append(GTK_MENU_SHELL(choices), items[i]);
  }
  auto refresh = [settings, language, items, caption, caption_id, update = std::move(update)] {
    gtk_label_set_text(GTK_LABEL(caption), Tr(caption_id));
    gtk_menu_item_set_label(GTK_MENU_ITEM(settings), Tr(Id::kAppMenu));
    gtk_menu_item_set_label(GTK_MENU_ITEM(language), Tr(Id::kLanguage));
    gtk_menu_item_set_label(GTK_MENU_ITEM(items.front()), Tr(Id::kSystem));
    gtk_check_menu_item_set_active(
        GTK_CHECK_MENU_ITEM(items[static_cast<size_t>(Preference())]), TRUE);
    update();
  };
  gtk_header_bar_pack_end(GTK_HEADER_BAR(header), bar);
  gtk_window_set_titlebar(window, header);
  gtk_widget_show_all(header);
  gtk_container_add(GTK_CONTAINER(window), content);
  refresh();
  for (auto* item : items) {
    g_signal_connect(
        item, "toggled", G_CALLBACK(+[](GtkCheckMenuItem* item, gpointer) {
          if (!gtk_check_menu_item_get_active(item)) {
            return;
          }
          auto choice = static_cast<Language>(GPOINTER_TO_INT(
              g_object_get_data(G_OBJECT(item), "wrd-language")));
          if (choice == Preference())
            return;
          if (SetLanguage(choice)) {
            LocalLanguageChanges().Notify();
            return;
          }
          // The setting could not be saved. Restore the previous radio
          // selection.
          for (auto* p =
                   gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(item));
               p; p = p->next) {
            if (GPOINTER_TO_INT(
                    g_object_get_data(G_OBJECT(p->data), "wrd-language")) ==
                static_cast<int>(Preference())) {
              gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(p->data),
                                             TRUE);
              break;
            }
          }
        }),
        nullptr);
  }
  WatchGtkLanguage(bar, std::move(refresh));
}
}  // namespace remote_desktop::l10n
