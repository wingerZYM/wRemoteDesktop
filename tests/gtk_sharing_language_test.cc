#include <gtk/gtk.h>

#include <cstdio>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "remote_desktop/app/l10n/gtk_language.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/linux/sharing_ui.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
GtkWidget* FindControl(GtkWidget* widget,
                       GType type,
                       const char* name = nullptr) {
  if (G_TYPE_CHECK_INSTANCE_TYPE(widget, type) &&
      (!name ||
       g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(widget)),
                 name) == 0)) {
    return widget;
  }
  if (!GTK_IS_CONTAINER(widget)) {
    return nullptr;
  }
  auto* children = gtk_container_get_children(GTK_CONTAINER(widget));
  GtkWidget* found = nullptr;
  for (auto* child = children; child && !found; child = child->next) {
    found = FindControl(GTK_WIDGET(child->data), type, name);
  }
  g_list_free(children);
  return found;
}
}  // namespace

TEST(GtkSharingTest, ConsentAndLiveBar) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  ASSERT_TRUE(profile.CreateUniqueTempDir());
  ASSERT_TRUE(
      g_setenv("XDG_CONFIG_HOME", profile.GetPath().value().c_str(), TRUE));
  gtk_init(nullptr, nullptr);
  using namespace remote_desktop::l10n;
  using remote_desktop::prefs::kUnlimitedReminder;
  EXPECT_TRUE(base::CreateDirectory(profile.GetPath().AppendASCII("wRD")));
  EXPECT_TRUE(base::WriteFile(
      profile.GetPath().AppendASCII("wRD").AppendASCII("language"),
      "  zh-CN\r\n"));
  ReloadLanguageForPrompt();
  EXPECT_EQ(Preference(), Language::kChinese);
  EXPECT_TRUE(SetLanguage(Language::kEnglish));
  auto* launcher = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  unsigned changes = 0;
  InstallGtkLauncherMenu(GTK_WINDOW(launcher), gtk_label_new(""),
                         [&] { ++changes; });
  auto first_child = [](GtkWidget* parent) {
    auto* children = gtk_container_get_children(GTK_CONTAINER(parent));
    GtkWidget* first = GTK_WIDGET(children->data);
    g_list_free(children);
    return first;
  };
  auto* header = gtk_window_get_titlebar(GTK_WINDOW(launcher));
  EXPECT_TRUE(GTK_IS_HEADER_BAR(header));
  GtkWidget* menu_bar = nullptr;
  auto* children = gtk_container_get_children(GTK_CONTAINER(header));
  for (auto* item = children; item; item = item->next) {
    if (GTK_IS_MENU_BAR(item->data)) {
      menu_bar = GTK_WIDGET(item->data);
    }
  }
  g_list_free(children);
  ASSERT_TRUE(menu_bar);
  auto* settings = first_child(menu_bar);
  auto* command =
      first_child(gtk_menu_item_get_submenu(GTK_MENU_ITEM(settings)));
  auto dialog = [&] {
    return GTK_DIALOG(g_object_get_data(G_OBJECT(launcher), "wrd-settings"));
  };
  for (bool save : {false, true}) {
    gtk_menu_item_activate(GTK_MENU_ITEM(command));
    auto* window = dialog();
    ASSERT_TRUE(window);
    gtk_menu_item_activate(GTK_MENU_ITEM(command));
    EXPECT_EQ(window, dialog());
    auto* content = gtk_dialog_get_content_area(window);
    auto* rail = GTK_LIST_BOX(FindControl(content, GTK_TYPE_LIST_BOX));
    ASSERT_TRUE(rail);
    EXPECT_TRUE(!gtk_list_box_get_row_at_index(rail, 4));
    auto page = [&](int index) {
      auto* row = gtk_list_box_get_row_at_index(rail, index);
      ASSERT_TRUE(row);
      EXPECT_TRUE(
          atk_object_get_name(gtk_widget_get_accessible(GTK_WIDGET(row))));
      gtk_list_box_select_row(rail, row);
      EXPECT_EQ(gtk_list_box_get_selected_row(rail), row);
    };
    auto field = [&](Id id) {
      auto* widget = FindControl(content, GTK_TYPE_COMBO_BOX, Tr(id));
      EXPECT_TRUE(widget);
      return GTK_COMBO_BOX(widget);
    };
    page(0);
    EXPECT_EQ(gtk_combo_box_get_active(field(Id::kLanguage)), 2);
    EXPECT_EQ(gtk_combo_box_get_active(field(Id::kPrefReminder)), 1);
    gtk_combo_box_set_active(field(Id::kLanguage), 1);
    gtk_combo_box_set_active(field(Id::kPrefReminder), 2);
    EXPECT_EQ(gtk_combo_box_get_active(field(Id::kPrefReminder)), 2);
    gtk_combo_box_set_active(field(Id::kPrefReminder), kUnlimitedReminder);
    page(1);
    gtk_combo_box_set_active(field(Id::kPrefCodec), 2);
    EXPECT_EQ(gtk_combo_box_get_active(field(Id::kPrefCodec)), 2);
    gtk_combo_box_set_active(field(Id::kPrefCodec),
                             remote_desktop::prefs::kPreferVP9);
    page(2);
    gtk_combo_box_set_active(field(Id::kPrefClipboard), 3);
    page(3);
    page(0);
    EXPECT_EQ(gtk_combo_box_get_active(field(Id::kPrefReminder)), kUnlimitedReminder);
    gtk_dialog_response(window,
                        save ? GTK_RESPONSE_ACCEPT : GTK_RESPONSE_CANCEL);
    EXPECT_TRUE(!dialog());
    using namespace remote_desktop::prefs;
    const auto stored = Read().values;
    EXPECT_EQ(stored[kCodec], save ? kPreferVP9 : kCodecAuto);
    EXPECT_EQ(stored[kReminder], save ? kUnlimitedReminder : 1);
    EXPECT_EQ(stored[kClipboard], save ? 3 : 0);
  }
  const auto timeout = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
  while (changes < 2 && g_get_monotonic_time() < timeout) {
    g_main_context_iteration(nullptr, FALSE);
    g_usleep(10000);
  }
  EXPECT_EQ(changes, 2u);
  EXPECT_EQ(Preference(), Language::kChinese);
  EXPECT_TRUE(SetLanguage(Language::kEnglish));
  gtk_widget_destroy(launcher);
  auto* prompt = remote_desktop::CreateSharingPrompt(true);
  auto* interval = GTK_COMBO_BOX(g_object_get_data(G_OBJECT(prompt), "wrd-reminder"));
  ASSERT_TRUE(interval);
  EXPECT_EQ(gtk_combo_box_get_active(interval), kUnlimitedReminder);
  gtk_combo_box_set_active(interval, 1);
  EXPECT_EQ(gtk_combo_box_get_active(interval), 1);
  EXPECT_EQ(remote_desktop::prefs::Read().values[remote_desktop::prefs::kReminder],
            kUnlimitedReminder);
  auto* cancel = gtk_dialog_get_widget_for_response(GTK_DIALOG(prompt),
                                                    GTK_RESPONSE_REJECT);
  EXPECT_EQ(gtk_window_get_default_widget(GTK_WINDOW(prompt)), cancel);
  EXPECT_EQ(std::string(gtk_button_get_label(GTK_BUTTON(cancel))), "Cancel");
  auto* bar = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  auto* message = gtk_label_new(nullptr);
  auto* stop = gtk_button_new();
  gtk_window_set_resizable(GTK_WINDOW(bar), FALSE);
  gtk_container_add(GTK_CONTAINER(bar), row);
  gtk_box_pack_start(GTK_BOX(row), message, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(row), stop, FALSE, FALSE, 0);
  remote_desktop::StyleSharingBar(GTK_WINDOW(bar), GTK_BOX(row),
                                  GTK_LABEL(message), stop);
  gtk_widget_show_all(bar);
  auto check_bar = [&] {
    auto* more = GTK_BUTTON(FindControl(row, GTK_TYPE_TOGGLE_BUTTON));
    ASSERT_TRUE(more);
    GtkRequisition compact;
    gtk_widget_get_preferred_size(row, nullptr, &compact);
    printf("GTK sharing row language %d size %d x %d\n",
           static_cast<int>(EffectiveLanguage()), compact.width,
           compact.height);
    GdkRectangle work;
    auto* display = gtk_widget_get_display(bar);
    auto* monitor = gdk_display_get_primary_monitor(display);
    gdk_monitor_get_workarea(
        monitor ? monitor : gdk_display_get_monitor(display, 0), &work);
    if (work.width >= 600) {
      EXPECT_LE(compact.height, 36);
    }
    for (int step : {0, 1, 2}) {
      const bool expanded = step == 1;
      GtkRequisition size;
      gtk_widget_get_preferred_size(row, nullptr, &size);
      EXPECT_LE(size.width + 30, work.width);
      EXPECT_TRUE(expanded ? size.height > compact.height
                           : size.height == compact.height);
      EXPECT_EQ(std::string(gtk_button_get_label(more)),
                Tr(expanded ? Id::kSharingLess : Id::kSharingMore));
      EXPECT_TRUE(gtk_widget_get_visible(stop) &&
                  gtk_widget_get_sensitive(stop));
      std::string text = Tr(Id::kSharingHeading);
      if (expanded) {
        text += std::string("\n") + Tr(Id::kSharingDetail);
      }
      EXPECT_EQ(std::string(gtk_label_get_text(GTK_LABEL(message))), text);
      if (step != 2) {
        gtk_button_clicked(more);
      }
    }
  };
  check_bar();
  GtkWidget* icon = first_child(row);
  EXPECT_TRUE(GTK_IS_IMAGE(icon));
  cairo_surface_t* surface = nullptr;
  g_object_get(icon, "surface", &surface, nullptr);
  ASSERT_TRUE(surface);
  double sx = 0, sy = 0;
  cairo_surface_get_device_scale(surface, &sx, &sy);
  EXPECT_EQ(sx, gtk_widget_get_scale_factor(icon));
  EXPECT_EQ(sy, sx);
  EXPECT_EQ(cairo_image_surface_get_width(surface), 18 * sx);
  cairo_surface_destroy(surface);
  EXPECT_EQ(std::string(gtk_button_get_label(GTK_BUTTON(stop))),
            "Stop sharing");
  EXPECT_TRUE(SetLanguage(Language::kChinese));
  const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
  while (std::string(gtk_button_get_label(GTK_BUTTON(stop))) != "停止共享" &&
         g_get_monotonic_time() < deadline) {
    g_main_context_iteration(nullptr, FALSE);
    g_usleep(10000);
  }
  EXPECT_EQ(std::string(gtk_button_get_label(GTK_BUTTON(stop))), "停止共享");
  check_bar();
  EXPECT_EQ(std::string(gtk_window_get_title(GTK_WINDOW(bar))),
            "远程协助 · 正在共享");
  EXPECT_EQ(std::string(gtk_button_get_label(GTK_BUTTON(cancel))), "Cancel");
  auto* next = remote_desktop::CreateSharingPrompt(false);
  EXPECT_EQ(std::string(gtk_window_get_title(GTK_WINDOW(next))),
            "远程协助 · 共享请求");
  EXPECT_EQ(gtk_window_get_default_widget(GTK_WINDOW(next)),
            gtk_dialog_get_widget_for_response(GTK_DIALOG(next),
                                               GTK_RESPONSE_REJECT));
  for (auto* window : {prompt, next, bar}) {
    gtk_widget_destroy(window);
  }
  puts("PASS GTK consent default, pending prompt and live sharing bar");
}
