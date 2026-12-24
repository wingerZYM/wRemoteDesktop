#include <gtk/gtk.h>

#include <cstdio>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/editor.h"
#include "remote_desktop/app/support/notices.h"
#include "remote_desktop/app/support/ui.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace sp = remote_desktop::support;
namespace ds = remote_desktop::diagnostics;
namespace loc = remote_desktop::l10n;
namespace {
GtkWidget* Find(GtkWidget* root, GType type) {
  if (G_TYPE_CHECK_INSTANCE_TYPE(root, type)) {
    return root;
  }
  if (!GTK_IS_CONTAINER(root)) {
    return nullptr;
  }
  auto* children = gtk_container_get_children(GTK_CONTAINER(root));
  GtkWidget* found = nullptr;
  for (auto* child = children; child && !found; child = child->next) {
    found = Find(GTK_WIDGET(child->data), type);
  }
  g_list_free(children);
  return found;
}
GtkWidget* FindNotice(GtkWidget* root, int index) {
  if (GTK_IS_BUTTON(root) && GPOINTER_TO_INT(g_object_get_data(
                                 G_OBJECT(root), "wrd-index")) == index + 1) {
    return root;
  }
  if (!GTK_IS_CONTAINER(root)) {
    return nullptr;
  }
  auto* children = gtk_container_get_children(GTK_CONTAINER(root));
  GtkWidget* found = nullptr;
  for (auto* p = children; p && !found; p = p->next) {
    found = FindNotice(GTK_WIDGET(p->data), index);
  }
  g_list_free(children);
  return found;
}
void Pump(int milliseconds) {
  auto end = g_get_monotonic_time() + milliseconds * 1000;
  while (g_get_monotonic_time() < end) {
    while (g_main_context_iteration(nullptr, FALSE)) {
    }
    g_usleep(1000);
  }
}
std::string Text(GtkWidget* window) {
  auto* widget = Find(window, GTK_TYPE_TEXT_VIEW);
  if (!widget) {
    std::string result;
    auto collect = [&](auto&& recurse, GtkWidget* node) -> void {
      if (GTK_IS_LABEL(node)) {
        result += std::string(gtk_label_get_text(GTK_LABEL(node))) + "\n";
      }
      if (GTK_IS_CONTAINER(node)) {
        auto* children = gtk_container_get_children(GTK_CONTAINER(node));
        for (auto* p = children; p; p = p->next) {
          recurse(recurse, GTK_WIDGET(p->data));
        }
        g_list_free(children);
      }
    };
    collect(collect, window);
    return result;
  }
  auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));
  GtkTextIter a, b;
  gtk_text_buffer_get_bounds(buffer, &a, &b);
  gchar* text = gtk_text_buffer_get_text(buffer, &a, &b, TRUE);
  std::string result(text);
  g_free(text);
  return result;
}
}  // namespace
namespace {
const char* preview_directory = nullptr;
}  // namespace

TEST(GtkSupportTest, LocalizedDiagnosticsAndLicense) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  ASSERT_TRUE(profile.CreateUniqueTempDir());
  g_setenv("XDG_CONFIG_HOME", profile.GetPath().value().c_str(), TRUE);
  gtk_init(nullptr, nullptr);
  EXPECT_TRUE(loc::SetLanguage(loc::Language::kEnglish));
  auto* owner = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  EXPECT_GT(sp::Notice(0).size(), 1000u);
  EXPECT_GT(sp::Notice(1).size(), 20000u);
  EXPECT_GT(sp::Notice(2).size(), 1000u);
  EXPECT_GT(sp::Notice(3).size(), 1000u);
  ds::Begin(false);
  ds::Observe("FIRST_FRAME 1920x1080");
  ds::Observe("VIDEO_DECODER codec=AV1 backend=dav1d");
  ds::ReceivedFrame(1920, 1080);
  ds::PaintedFrame("OpenGL", 1);
  ds::VideoTiming(1200, 40, 4, 6);
  for (auto page : {sp::Page::kAbout, sp::Page::kConnection,
                    sp::Page::kDiagnostics, sp::Page::kLicenses}) {
    sp::ShowGtkWindow(GTK_WINDOW(owner), page);
    Pump(200);
    GtkWidget* window = nullptr;
    auto* windows = gtk_window_list_toplevels();
    for (auto* p = windows; p; p = p->next) {
      auto* candidate = GTK_WIDGET(p->data);
      if (gtk_widget_get_visible(candidate) &&
          std::string(gtk_window_get_title(GTK_WINDOW(candidate))) ==
              sp::PageTitle(page)) {
        window = candidate;
      }
    }
    g_list_free(windows);
    ASSERT_TRUE(window);
    std::string initial = Text(window);
    EXPECT_TRUE(!initial.empty());
    if (page == sp::Page::kAbout) {
      EXPECT_TRUE(!Find(window, GTK_TYPE_TEXT_VIEW));
      EXPECT_NE(initial.find("wRemoteDesktop"), std::string::npos);
      EXPECT_NE(initial.find("BSD-3-Clause"), std::string::npos);
      EXPECT_NE(initial.find(sp::AboutVersion()), std::string::npos);
    }
    if (page == sp::Page::kLicenses) {
      EXPECT_TRUE(!Find(window, GTK_TYPE_COMBO_BOX));
      for (int index : {1, 2, 0}) {
        auto* item = FindNotice(window, index);
        ASSERT_TRUE(item);
        gtk_button_clicked(GTK_BUTTON(item));
        EXPECT_EQ(Text(window), sp::NoticeText(index));
      }
      auto* search = Find(window, GTK_TYPE_SEARCH_ENTRY);
      ASSERT_TRUE(search);
      gtk_entry_set_text(GTK_ENTRY(search), "Redistribution");
      g_signal_emit_by_name(search, "activate");
      auto* buffer = gtk_text_view_get_buffer(
          GTK_TEXT_VIEW(Find(window, GTK_TYPE_TEXT_VIEW)));
      GtkTextIter a, b;
      EXPECT_TRUE(gtk_text_buffer_get_selection_bounds(buffer, &a, &b));
    }
    Pump(80);
    if (preview_directory) {
      auto* pixels = cairo_image_surface_create(
          CAIRO_FORMAT_ARGB32, gtk_widget_get_allocated_width(window),
          gtk_widget_get_allocated_height(window));
      auto* cr = cairo_create(pixels);
      gtk_widget_draw(window, cr);
      cairo_destroy(cr);
      auto path =
          base::FilePath(preview_directory)
              .AppendASCII("gtk-" + std::to_string(static_cast<int>(page)) +
                           "-en.png");
      EXPECT_EQ(cairo_surface_write_to_png(pixels, path.value().c_str()),
                CAIRO_STATUS_SUCCESS);
      cairo_surface_destroy(pixels);
    }
    EXPECT_TRUE(loc::SetLanguage(loc::Language::kChinese));
    Pump(600);
    EXPECT_EQ(std::string(gtk_window_get_title(GTK_WINDOW(window))),
              sp::PageTitle(page));
    Pump(80);
    if (preview_directory) {
      auto* pixels = cairo_image_surface_create(
          CAIRO_FORMAT_ARGB32, gtk_widget_get_allocated_width(window),
          gtk_widget_get_allocated_height(window));
      auto* cr = cairo_create(pixels);
      gtk_widget_draw(window, cr);
      cairo_destroy(cr);
      auto path =
          base::FilePath(preview_directory)
              .AppendASCII("gtk-" + std::to_string(static_cast<int>(page)) +
                           ".png");
      EXPECT_EQ(cairo_surface_write_to_png(pixels, path.value().c_str()),
                CAIRO_STATUS_SUCCESS);
      cairo_surface_destroy(pixels);
    }
    if (page == sp::Page::kConnection || page == sp::Page::kDiagnostics) {
      auto* expander = Find(window, GTK_TYPE_EXPANDER);
      ASSERT_TRUE(expander);
      EXPECT_TRUE(!gtk_expander_get_expanded(GTK_EXPANDER(expander)));
      auto before = Text(window);
      gtk_expander_set_expanded(GTK_EXPANDER(expander), TRUE);
      Pump(200);
      if (page == sp::Page::kDiagnostics) {
        EXPECT_EQ(Text(window), before);
      }
      Pump(80);
      if (preview_directory) {
        auto* surface = cairo_image_surface_create(
            CAIRO_FORMAT_ARGB32, gtk_widget_get_allocated_width(window),
            gtk_widget_get_allocated_height(window));
        auto* cr = cairo_create(surface);
        gtk_widget_draw(window, cr);
        cairo_destroy(cr);
        auto path =
            base::FilePath(preview_directory)
                .AppendASCII("gtk-" + std::to_string(static_cast<int>(page)) +
                             "-expanded.png");
        EXPECT_EQ(cairo_surface_write_to_png(surface, path.value().c_str()),
                  CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(surface);
      }
      gtk_expander_set_expanded(GTK_EXPANDER(expander), FALSE);
      Pump(50);
    }
    gtk_widget_destroy(window);
    Pump(10);
    EXPECT_TRUE(loc::SetLanguage(loc::Language::kEnglish));
  }
  for (bool english : {false, true}) {
    EXPECT_TRUE(loc::SetLanguage(english ? loc::Language::kEnglish
                                         : loc::Language::kChinese));
    sp::ShowGtkSettings(GTK_WINDOW(owner));
    auto* settings =
        GTK_WIDGET(g_object_get_data(G_OBJECT(owner), "wrd-settings"));
    ASSERT_TRUE(settings);
    auto* rail = GTK_LIST_BOX(Find(settings, GTK_TYPE_LIST_BOX));
    ASSERT_TRUE(rail);
    Pump(150);
    for (int i = 0; i < 4; ++i) {
      auto* row = gtk_list_box_get_row_at_index(rail, i);
      ASSERT_TRUE(row);
      gtk_list_box_select_row(rail, row);
      Pump(150);
      EXPECT_EQ(gtk_list_box_get_selected_row(rail), row);
      EXPECT_NE(
          Text(settings).find(loc::Tr(remote_desktop::prefs::kPages.at(i))),
          std::string::npos);
      if (preview_directory) {
        auto* surface = cairo_image_surface_create(
            CAIRO_FORMAT_ARGB32, gtk_widget_get_allocated_width(settings),
            gtk_widget_get_allocated_height(settings));
        auto* cr = cairo_create(surface);
        gtk_widget_draw(settings, cr);
        cairo_destroy(cr);
        auto path = base::FilePath(preview_directory)
                        .AppendASCII("gtk-settings-" + std::to_string(i) +
                                     (english ? "-en.png" : "-zh.png"));
        EXPECT_EQ(cairo_surface_write_to_png(surface, path.value().c_str()),
                  CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(surface);
      }
      auto* toggle = Find(settings, GTK_TYPE_SWITCH);
      if (i < 3) {
        ASSERT_TRUE(toggle);
        if (i == 1) {
          EXPECT_TRUE(!gtk_widget_is_sensitive(toggle));
        }
        if (i == 0 || i == 2) {
          auto* button = GTK_SWITCH(toggle);
          const bool before = gtk_switch_get_active(button);
          gtk_switch_set_active(button, !before);
          EXPECT_NE(Text(settings).find(loc::Tr(loc::Id::kPrefDraft)),
                    std::string::npos);
          gtk_switch_set_active(button, before);
          EXPECT_NE(Text(settings).find(loc::Tr(loc::Id::kPrefLocal)),
                    std::string::npos);
        }
      } else {
        EXPECT_TRUE(!toggle);
        EXPECT_NE(Text(settings).find(loc::Tr(loc::Id::kPrefNotConnected)),
                  std::string::npos);
      }
    }
    gtk_dialog_response(GTK_DIALOG(settings), GTK_RESPONSE_CANCEL);
    EXPECT_TRUE(!g_object_get_data(G_OBJECT(owner), "wrd-settings"));
  }
  gtk_widget_destroy(owner);
  puts(
      "PASS GTK native support windows, offline notices, language changes and "
      "teardown");
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  if (argc > 1) {
    preview_directory = UNSAFE_BUFFERS(argv[1]);
  }
  return RUN_ALL_TESTS();
}
