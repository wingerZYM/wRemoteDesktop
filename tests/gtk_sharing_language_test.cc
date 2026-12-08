#include <gtk/gtk.h>

#include <cstdio>

#include "base/files/file_util.h"
#include "remote_desktop/app/l10n/gtk_language.h"
#include "base/at_exit.h"
#include "base/check.h"
#include "base/files/scoped_temp_dir.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/host/linux/sharing_ui.h"

int main(int argc, char** argv) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  CHECK(profile.CreateUniqueTempDir());
  CHECK(g_setenv("XDG_CONFIG_HOME", profile.GetPath().value().c_str(), TRUE));
  gtk_init(&argc, &argv);
  using namespace remote_desktop::l10n;
  CHECK(SetLanguage(Language::kEnglish));
  CHECK(base::WriteFile(profile.GetPath().AppendASCII("wRD").AppendASCII("language"), "  zh-CN\r\n"));
  ReloadLanguageForPrompt();
  CHECK_EQ(Preference(), Language::kChinese);
  CHECK(SetLanguage(Language::kEnglish));
  auto* launcher = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  unsigned changes = 0;
  InstallGtkLauncherMenu(GTK_WINDOW(launcher), gtk_label_new(""), Id::kHostCaption,
                         [&] { ++changes; });
  auto first_child = [](GtkWidget* parent) {
    auto* children = gtk_container_get_children(GTK_CONTAINER(parent));
    GtkWidget* first = GTK_WIDGET(children->data);
    g_list_free(children);
    return first;
  };
  auto* header = gtk_window_get_titlebar(GTK_WINDOW(launcher));
  CHECK(GTK_IS_HEADER_BAR(header));
  GtkWidget* menu_bar = nullptr;
  auto* children = gtk_container_get_children(GTK_CONTAINER(header));
  for (auto* item = children; item; item = item->next) {
    if (GTK_IS_MENU_BAR(item->data))
      menu_bar = GTK_WIDGET(item->data);
  }
  g_list_free(children);
  CHECK(menu_bar);
  auto* settings = first_child(menu_bar);
  auto* language = first_child(gtk_menu_item_get_submenu(GTK_MENU_ITEM(settings)));
  auto* choices = gtk_menu_item_get_submenu(GTK_MENU_ITEM(language));
  auto* items = gtk_container_get_children(GTK_CONTAINER(choices));
  gtk_menu_item_activate(GTK_MENU_ITEM(g_list_nth_data(items, 1)));
  CHECK_EQ(changes, 2u);
  CHECK_EQ(Preference(), Language::kChinese);
  gtk_menu_item_activate(GTK_MENU_ITEM(g_list_nth_data(items, 2)));
  g_list_free(items);
  gtk_widget_destroy(launcher);
  auto* prompt = remote_desktop::CreateSharingPrompt(true);
  auto* cancel = gtk_dialog_get_widget_for_response(GTK_DIALOG(prompt),
                                                    GTK_RESPONSE_REJECT);
  CHECK_EQ(gtk_window_get_default_widget(GTK_WINDOW(prompt)), cancel);
  CHECK_EQ(std::string(gtk_button_get_label(GTK_BUTTON(cancel))), "Cancel");
  auto* bar = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto* message = gtk_label_new(nullptr);
  auto* stop = gtk_button_new();
  gtk_container_add(GTK_CONTAINER(bar), row);
  gtk_box_pack_start(GTK_BOX(row), message, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(row), stop, FALSE, FALSE, 0);
  remote_desktop::StyleSharingBar(GTK_WINDOW(bar), GTK_BOX(row),
                                  GTK_LABEL(message), stop);
  gtk_widget_show_all(bar);
  GtkWidget* icon = first_child(row);
  CHECK(GTK_IS_IMAGE(icon));
  cairo_surface_t* surface = nullptr;
  g_object_get(icon, "surface", &surface, nullptr);
  CHECK(surface);
  double sx = 0, sy = 0;
  cairo_surface_get_device_scale(surface, &sx, &sy);
  CHECK_EQ(sx, gtk_widget_get_scale_factor(icon));
  CHECK_EQ(sy, sx);
  CHECK_EQ(cairo_image_surface_get_width(surface), 30 * sx);
  cairo_surface_destroy(surface);
  CHECK_EQ(std::string(gtk_button_get_label(GTK_BUTTON(stop))), "Stop sharing");
  CHECK(SetLanguage(Language::kChinese));
  const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
  while (std::string(gtk_button_get_label(GTK_BUTTON(stop))) != "停止共享" &&
         g_get_monotonic_time() < deadline) {
    g_main_context_iteration(nullptr, FALSE);
    g_usleep(10000);
  }
  CHECK_EQ(std::string(gtk_button_get_label(GTK_BUTTON(stop))), "停止共享");
  CHECK_EQ(std::string(gtk_window_get_title(GTK_WINDOW(bar))),
           "远程协助 · 正在共享");
  CHECK_EQ(std::string(gtk_button_get_label(GTK_BUTTON(cancel))), "Cancel");
  auto* next = remote_desktop::CreateSharingPrompt(false);
  CHECK_EQ(std::string(gtk_window_get_title(GTK_WINDOW(next))),
           "远程协助 · 共享请求");
  CHECK_EQ(gtk_window_get_default_widget(GTK_WINDOW(next)),
           gtk_dialog_get_widget_for_response(GTK_DIALOG(next),
                                              GTK_RESPONSE_REJECT));
  for (auto* window : {prompt, next, bar}) {
    gtk_widget_destroy(window);
  }
  puts("PASS GTK consent default, pending prompt and live sharing bar");
}
