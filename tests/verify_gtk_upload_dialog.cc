#include <gdk/gdkwayland.h>

#include <cstdio>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/linux/conversation_panel.h"
#include "remote_desktop/shared/linux/local_action.h"
#include "remote_desktop/shared/linux/upload_dialog.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
GtkWidget* Window(bool picker) {
  GtkWidget* found = nullptr;
  GList* list = gtk_window_list_toplevels();
  for (auto* node = list; node; node = node->next) {
    auto* widget = GTK_WIDGET(node->data);
    if (GTK_IS_DIALOG(widget) && gtk_widget_get_visible(widget) &&
        static_cast<bool>(GTK_IS_FILE_CHOOSER(widget)) == picker) {
      found = widget;
      break;
    }
  }
  g_list_free(list);
  return found;
}

void Until(auto condition) {
  auto deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
  while (!condition()) {
    ASSERT_TRUE(g_get_monotonic_time() < deadline);
    while (gtk_events_pending()) {
      gtk_main_iteration_do(FALSE);
    }
    g_usleep(1000);
  }
}

void Click(GtkWidget* dialog, int response) {
  ASSERT_TRUE(dialog);
  gtk_button_clicked(GTK_BUTTON(
      gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), response)));
}
void CheckConversationCallbacks() {
  using remote_desktop::Conversation;
  Conversation conversation;
  Conversation::View view;
  int callbacks = 0;
  conversation.SetSender(base::BindRepeating(
      [](Conversation* model, Conversation::View* current, int* calls,
         std::string) {
        EXPECT_TRUE(model->Read(current->revision, current) &&
                    current->entries.size() == 1);
        ++*calls;
      },
      &conversation, &view, &callbacks));
  conversation.SetFocusHandler(base::BindRepeating(
      [](Conversation* model, int* calls, bool focused) {
        EXPECT_TRUE(focused && model->online());
        ++*calls;
      },
      &conversation, &callbacks));
  auto accepted = base::BindRepeating(
      [](Conversation* model, Conversation::View* current, int* calls) {
        EXPECT_TRUE(model->Read(current->revision, current) &&
                    !current->can_accept);
        ++*calls;
      },
      &conversation, &view, &callbacks);
  EXPECT_TRUE(conversation.Send("你好"));
  conversation.SetEditing(true);
  const auto id = conversation.StartFile(false, "资料.txt", 12, accepted, {});
  conversation.FileAction(id, true);
  conversation.FileAction(id, true);
  EXPECT_TRUE(callbacks == 3);
  std::puts(
      "PASS conversation callbacks can read the updated state without "
      "deadlock");
}

void CheckWaylandHostPopup() {
  if (!GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default())) {
    return;
  }
  auto& model = remote_desktop::Conversation::Get();
  remote_desktop::GtkConversationPanel panel;
  auto* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  auto* content = panel.Create(base::BindRepeating([] {}), /*host=*/true);
  gtk_container_add(GTK_CONTAINER(window), content);
  gtk_widget_show(content);
  bool paused = false;
  model.SetFocusHandler(base::BindRepeating(
      [](bool* state, bool editing) { *state = editing; }, &paused));
  g_signal_connect(window, "map", G_CALLBACK(+[](GtkWidget*, gpointer data) {
                     EXPECT_TRUE(*static_cast<bool*>(data) &&
                                 remote_desktop::wayland_panel_open.load());
                   }),
                   &paused);
  model.Incoming(1, "你好");
  panel.Refresh(false);
  EXPECT_TRUE(paused && gtk_widget_get_mapped(window));
  panel.Detach();
  gtk_widget_destroy(window);
  model.SetFocusHandler({});
  remote_desktop::wayland_panel_open.store(false);
  std::puts(
      "PASS Wayland Host pauses remote input before mapping incoming chat");
}

void CheckConversationFormatting() {
  using remote_desktop::Conversation;
  auto& conversation = Conversation::Get();
  remote_desktop::GtkConversationPanel panel;
  auto* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  auto* content = panel.Create(base::BindRepeating([] {}));
  gtk_container_add(GTK_CONTAINER(window), content);
  gtk_widget_show(content);
  conversation.SetSender(base::BindRepeating([](std::string) {}));
  panel.Refresh(false);
  EXPECT_TRUE(!gtk_widget_get_visible(window));
  conversation.Incoming(1, "你好");
  panel.Refresh(false);
  EXPECT_TRUE(gtk_widget_get_mapped(window));
  gtk_widget_hide(window);
  EXPECT_TRUE(conversation.Send("收到"));
  panel.Refresh(false);
  EXPECT_TRUE(!gtk_widget_get_visible(window));
  auto action = base::BindRepeating([] {});
  const auto id = conversation.StartFile(false, "资料.txt", 12, action, action);
  panel.Refresh(false);
  EXPECT_TRUE(gtk_widget_get_mapped(window));
  auto child = [](GtkWidget* box, unsigned index) {
    auto* children = gtk_container_get_children(GTK_CONTAINER(box));
    auto* widget = GTK_WIDGET(g_list_nth_data(children, index));
    g_list_free(children);
    EXPECT_TRUE(widget);
    return widget;
  };
  auto check_centered = [&](GtkWidget* card, bool pair) {
    gtk_container_check_resize(GTK_CONTAINER(window));
    auto* actions = child(card, 2);
    auto* first = child(actions, pair ? 0 : 1);
    auto* last = child(actions, 1);
    ASSERT_TRUE(gtk_widget_get_mapped(first) && gtk_widget_get_mapped(last));
    int left = 0;
    int right = 0;
    ASSERT_TRUE(gtk_widget_translate_coordinates(first, card, 0, 0, &left, nullptr));
    ASSERT_TRUE(gtk_widget_translate_coordinates(
        last, card, gtk_widget_get_allocated_width(last), 0, &right, nullptr));
    EXPECT_GT(right, left);
    EXPECT_NEAR(left, gtk_widget_get_allocated_width(card) - right, 1);
  };
  auto* history = child(child(child(content, 0), 0), 0);
  auto bubble = [&](int index) { return child(child(history, index), 1); };
  auto label = [](GtkWidget* w) {
    return std::string(gtk_label_get_text(GTK_LABEL(w)));
  };
  EXPECT_TRUE(gtk_widget_get_halign(bubble(0)) == GTK_ALIGN_START);
  EXPECT_TRUE(gtk_widget_get_halign(bubble(1)) == GTK_ALIGN_END);
  EXPECT_TRUE(label(child(bubble(0), 0)) == "你好");
  EXPECT_TRUE(label(child(bubble(1), 0)) == "收到");
  EXPECT_TRUE(label(child(child(history, 0), 0)) == "今天");
  auto* outgoing_caption = child(child(history, 1), 2);
  const auto time = label(outgoing_caption).substr(0, 5);
  EXPECT_TRUE(time.size() == 5 && time[2] == ':');
  check_centered(bubble(2), true);
  gtk_widget_hide(window);
  conversation.Delivered(1);
  panel.Refresh(false);
  EXPECT_TRUE(!gtk_widget_get_visible(window));
  EXPECT_TRUE(label(outgoing_caption) == time + " · 已送达");
  auto* card = bubble(2);
  auto file_text = [&](GtkWidget* bubble) {
    return label(child(child(bubble, 0), 1));
  };
  auto* progress = child(card, 1);
  EXPECT_TRUE(GTK_IS_PROGRESS_BAR(progress) &&
              !gtk_widget_get_visible(progress));
  auto* actions = child(card, 2);
  EXPECT_TRUE(gtk_widget_get_halign(card) == GTK_ALIGN_START);
  EXPECT_TRUE(gtk_widget_get_visible(child(actions, 0)));
  gtk_button_clicked(GTK_BUTTON(child(actions, 0)));
  conversation.FileProgress(id, 6, 12, 1024);
  conversation.Incoming(2, "稍等");
  panel.Refresh(false);
  EXPECT_TRUE(gtk_widget_get_mapped(window));
  EXPECT_TRUE(gtk_widget_get_visible(progress));
  EXPECT_EQ(gtk_progress_bar_get_fraction(GTK_PROGRESS_BAR(progress)), 0.5);
  check_centered(card, false);
  EXPECT_TRUE(bubble(2) == card && !gtk_widget_get_visible(child(actions, 0)));
  EXPECT_TRUE(file_text(card) == "资料.txt\n传输中 50% · 1.0 KiB/s\n6 B / 12 B");
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kEnglish));
  panel.Refresh(false);
  EXPECT_TRUE(bubble(2) == card &&
              file_text(card) == "资料.txt\nTransferring 50% · 1.0 KiB/s\n6 B / 12 B");
  check_centered(card, false);
  EXPECT_TRUE(label(outgoing_caption) == time + " · Delivered");
  EXPECT_TRUE(!gtk_widget_get_can_focus(child(bubble(0), 0)));
  EXPECT_TRUE(gtk_label_get_selectable(GTK_LABEL(child(bubble(0), 0))));
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  conversation.FileStatus(id, remote_desktop::l10n::Id::kSavingFile,
                          Conversation::FilePhase::kSaving);
  panel.Refresh(false);
  EXPECT_TRUE(!gtk_widget_get_visible(progress));
  EXPECT_TRUE(bubble(2) == card && !gtk_widget_get_visible(actions));
  EXPECT_EQ(file_text(card), "资料.txt\n12 字节\n正在保存…");
  base::ScopedTempDir saved;
  ASSERT_TRUE(saved.CreateUniqueTempDir());
  auto path = saved.GetPath().AppendASCII("renamed.txt");
  ASSERT_TRUE(base::WriteFile(path, "test"));
  conversation.FileStatus(id, remote_desktop::l10n::Id::kSaved,
                          Conversation::FilePhase::kSaved, 0, path);
  panel.Refresh(false);
  EXPECT_TRUE(!gtk_widget_get_visible(progress));
  EXPECT_TRUE(bubble(2) == card && gtk_widget_get_visible(actions));
  EXPECT_EQ(file_text(card), "renamed.txt\n12 字节\n已保存");
  auto* reveal = GTK_BUTTON(child(actions, 0));
  EXPECT_EQ(std::string(gtk_button_get_label(reveal)), "在文件夹中显示");
  ASSERT_TRUE(base::DeleteFile(path));
  gtk_button_clicked(reveal);
  panel.Refresh(false);
  EXPECT_TRUE(gtk_widget_get_visible(actions));
  conversation.RevealFile(id, [](const base::FilePath&) {
    ADD_FAILURE();
    return false;
  });
  panel.Refresh(false);
  EXPECT_FALSE(gtk_widget_get_visible(actions));
  EXPECT_NE(file_text(card).find("移动或删除"), std::string::npos);
  const auto send_id = conversation.StartFile(true, {}, 0, {}, action);
  conversation.FileName(send_id, "回传.txt", 0);
  panel.Refresh(false);
  EXPECT_TRUE(gtk_widget_get_halign(bubble(4)) == GTK_ALIGN_END);
  check_centered(bubble(4), false);
  conversation.FileAction(id, false);
  Conversation::View snapshot;
  EXPECT_TRUE(conversation.Read(0, &snapshot) && snapshot.file_id == send_id &&
              snapshot.can_cancel);
  GtkWidget* pinned = bubble(4);
  for (uint64_t i = 0; i < 140; ++i) {
    conversation.Incoming(10 + i, "继续聊天");
  }
  panel.Refresh(false);
  EXPECT_TRUE(bubble(0) == pinned);
  conversation.FileStatus(send_id, remote_desktop::l10n::Id::kTransferCanceled,
                          Conversation::FilePhase::kCanceled);
  panel.Refresh(false);
  EXPECT_TRUE(bubble(0) == pinned &&
              file_text(pinned) == "回传.txt\n0 字节\n已取消");
  conversation.SetSender({});
  auto* adjustment = gtk_scrolled_window_get_vadjustment(
      GTK_SCROLLED_WINDOW(child(content, 0)));
  EXPECT_TRUE(g_signal_handler_find(adjustment, G_SIGNAL_MATCH_DATA, 0, 0,
                                    nullptr, nullptr, &panel));
  panel.Detach();
  EXPECT_TRUE(!g_signal_handler_find(adjustment, G_SIGNAL_MATCH_DATA, 0, 0,
                                     nullptr, nullptr, &panel));
  gtk_widget_destroy(window);
  std::puts(
      "PASS GTK message sides, timestamps, delivery receipt and inline "
      "transfer lifecycle");
}
}  // namespace

TEST(GtkUploadTest, ConsentPickerAndCancellation) {
  base::ScopedTempDir profile;
  ASSERT_TRUE(profile.CreateUniqueTempDir());
  ASSERT_TRUE(
      g_setenv("XDG_CONFIG_HOME", profile.GetPath().value().c_str(), TRUE));
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  g_setenv("GSETTINGS_BACKEND", "memory", TRUE);
  gtk_init(nullptr, nullptr);
  GtkWidget* owner = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  GtkWidget* result = gtk_label_new("");
  gtk_container_add(GTK_CONTAINER(owner), result);
  gtk_widget_show_all(owner);
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  auto path = tmp.GetPath().AppendASCII("example.txt");
  EXPECT_TRUE(base::WriteFile(path, "original"));
  GdkWindow* owner_surface = gtk_widget_get_window(owner);
  GdkMonitor* monitor = gdk_display_get_monitor_at_window(
      gdk_window_get_display(owner_surface), owner_surface);
  GdkRectangle work;
  gdk_monitor_get_workarea(monitor, &work);
  GSettings* chooser_settings = g_settings_new("org.gtk.Settings.FileChooser");
  for (bool sender : {false, true}) {
    EXPECT_TRUE(g_settings_set(chooser_settings, "window-size", "(ii)",
                               work.width + 200, work.height + 150));
    base::FilePath selected;
    bool canceled = false;
    auto ui = remote_desktop::MakeGtkUploadDialog(GTK_WINDOW(owner),
                                                  GTK_LABEL(result));
    ui->Show(sender, "资料.txt", 12,
             base::BindOnce([](base::FilePath* out,
                               base::FilePath p) { *out = std::move(p); },
                            &selected),
             base::BindOnce([](bool* flag) { *flag = true; }, &canceled));
    if (!sender) {
      EXPECT_TRUE(Window(false) && !Window(true) && selected.empty());
      Click(Window(false), GTK_RESPONSE_ACCEPT);
    }
    GtkWidget* picker = Window(true);
    EXPECT_TRUE(picker && selected.empty());
    auto* confirm = gtk_dialog_get_widget_for_response(GTK_DIALOG(picker),
                                                       GTK_RESPONSE_ACCEPT);
    Until([&] {
      int x, y, root_x, root_y;
      if (!gtk_widget_get_mapped(confirm) ||
          !gtk_widget_translate_coordinates(confirm, picker, 0, 0, &x, &y)) {
        return false;
      }
      const int width = gtk_widget_get_allocated_width(picker);
      const int height = gtk_widget_get_allocated_height(picker);
      const int button_width = gtk_widget_get_allocated_width(confirm);
      const int button_height = gtk_widget_get_allocated_height(confirm);
      if (width > work.width || height > work.height || button_width <= 1 ||
          button_height <= 1 || x < 0 || y < 0 || x + button_width > width ||
          y + button_height > height) {
        return false;
      }
      // Wayland lets only the compositor see global window positions.
      if (GDK_IS_WAYLAND_DISPLAY(gtk_widget_get_display(picker))) {
        return true;
      }
      gdk_window_get_origin(gtk_widget_get_window(picker), &root_x, &root_y);
      x += root_x;
      y += root_y;
      return x >= work.x && y >= work.y &&
             x + button_width <= work.x + work.width &&
             y + button_height <= work.y + work.height;
    });
    if (sender) {
      EXPECT_TRUE(gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(picker),
                                                path.value().c_str()));
    } else {
      EXPECT_TRUE(gtk_file_chooser_set_current_folder(
          GTK_FILE_CHOOSER(picker), tmp.GetPath().value().c_str()));
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(picker),
                                        "example.txt");
    }
    auto ready = [&](const base::FilePath& expected) {
      auto* name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(picker));
      bool match = name && expected.value() == name;
      g_free(name);
      return match &&
             gtk_widget_is_sensitive(gtk_dialog_get_widget_for_response(
                 GTK_DIALOG(picker), GTK_RESPONSE_ACCEPT));
    };
    Until([&] { return ready(path); });
    if (!sender) {
      Click(picker, GTK_RESPONSE_ACCEPT);
      Until([&] {
        return std::string_view(gtk_window_get_title(GTK_WINDOW(picker))) ==
               "同名文件已存在，请换一个文件名";
      });
      EXPECT_TRUE(selected.empty() && Window(true) == picker);
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(picker), "saved.txt");
    }
    const auto expected =
        sender ? path : tmp.GetPath().AppendASCII("saved.txt");
    Until([&] { return ready(expected); });
    Click(picker, GTK_RESPONSE_ACCEPT);
    Until([&] { return !selected.empty(); });
    EXPECT_TRUE(selected == expected && !Window(true) && !canceled);
    ui->Progress(4, 12);
    GList* children = gtk_container_get_children(
        GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(Window(false)))));
    bool progress = false;
    for (auto* node = children; node; node = node->next) {
      if (GTK_IS_PROGRESS_BAR(node->data)) {
        progress = gtk_widget_get_visible(GTK_WIDGET(node->data)) &&
                   gtk_progress_bar_get_fraction(
                       GTK_PROGRESS_BAR(node->data)) == 4.0 / 12;
      }
    }
    g_list_free(children);
    EXPECT_TRUE(progress);
    Click(Window(false), GTK_RESPONSE_CANCEL);
    EXPECT_TRUE(canceled);
    ui->Result("UPLOAD_CANCELED");
    EXPECT_TRUE(std::string_view(gtk_label_get_text(GTK_LABEL(result))) ==
                "文件传输已取消。");
  }
  g_object_unref(chooser_settings);
  std::puts("PASS send and save buttons fit inside the desktop work area");
  // The other endpoint can withdraw while the local chooser is open.
  {
    bool declined = false;
    auto ui = remote_desktop::MakeGtkUploadDialog(GTK_WINDOW(owner),
                                                  GTK_LABEL(result));
    ui->Show(false, "file.txt", 7, {},
             base::BindOnce([](bool* b) { *b = true; }, &declined));
    Click(Window(false), GTK_RESPONSE_CANCEL);
    EXPECT_TRUE(declined && !Window(true));
  }
  {
    auto ui = remote_desktop::MakeGtkUploadDialog(GTK_WINDOW(owner),
                                                  GTK_LABEL(result));
    ui->Show(true, {}, 0, {}, {});
    EXPECT_TRUE(Window(true));
  }
  EXPECT_TRUE(!Window(true) && !Window(false));
  const auto preference =
      profile.GetPath().AppendASCII("wRD").AppendASCII("settings.json");
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kEnglish));
  // Simulate a different process changing the file between the two prompts.
  EXPECT_TRUE(
      base::WriteFile(preference, R"({"schemaVersion":1,"language":"zh-CN"})"));
  {
    auto ui = remote_desktop::MakeGtkUploadDialog(GTK_WINDOW(owner),
                                                  GTK_LABEL(result));
    ui->Show(false, "资料.txt", 1, base::BindOnce([](base::FilePath) {}), {});
    EXPECT_EQ(std::string(gtk_window_get_title(GTK_WINDOW(Window(false)))),
              "wRD · 接收文件");
    EXPECT_TRUE(base::WriteFile(preference,
                                R"({"schemaVersion":1,"language":"en-US"})"));
    Click(Window(false), GTK_RESPONSE_ACCEPT);
    auto* picker = Window(true);
    ASSERT_TRUE(picker);
    EXPECT_EQ(std::string(gtk_window_get_title(GTK_WINDOW(picker))),
              "Receive file · Choose a new file name");
    auto* save = gtk_dialog_get_widget_for_response(GTK_DIALOG(picker),
                                                    GTK_RESPONSE_ACCEPT);
    EXPECT_EQ(std::string(gtk_button_get_label(GTK_BUTTON(save))),
              "Accept and save");
  }
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  gtk_widget_destroy(owner);
  CheckConversationCallbacks();
  CheckConversationFormatting();
  CheckWaylandHostPopup();
  std::puts(
      "PASS GTK send, receive, explicit save, progress, cancel and remote "
      "withdrawal");
}
