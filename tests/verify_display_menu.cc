#include <cstdio>
#include <string>
#include <string_view>
#include "testing/gtest/include/gtest/gtest.h"

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "build/build_config.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/viewer/viewer_window.h"
#include "remoting/proto/control.pb.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"
#include "viewer_client.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "remote_desktop/viewer/win/quality_menu.h"
#else
#include <gtk/gtk.h>
#endif

namespace {
#if BUILDFLAG(IS_WIN)
void ChooseOtherDisplay() {
  HWND window = FindWindowW(L"ChromiumRemoteDesktopViewer", nullptr);
  EXPECT_TRUE(window);
  HMENU menu = GetSubMenu(GetMenu(window), 0);
  wchar_t text[64]{};
  auto bar = GetMenu(window);
  remote_desktop::QualityMenu quality;
  const int initial = GetMenuItemCount(bar);
  quality.Refresh(window, false);
  EXPECT_TRUE(GetMenuItemCount(bar) == initial);
  quality.Refresh(window, true);
  EXPECT_TRUE(GetMenuItemCount(bar) == initial + 1);
  auto modes = GetSubMenu(bar, 2);
  EXPECT_TRUE(modes && GetMenuItemCount(modes) == 4);
  for (UINT i = 0; i < 4; ++i) {
    EXPECT_TRUE(quality.Handle(GetMenuItemID(modes, i)));
    EXPECT_TRUE(static_cast<UINT>(quality.selected()) == i);
    EXPECT_TRUE(GetMenuState(modes, i, MF_BYPOSITION) & MF_CHECKED);
  }
  quality.Refresh(window, true, true);
  EXPECT_TRUE(quality.selected() == remote_desktop::Quality::kNative);
  quality.Refresh(window, false);
  EXPECT_TRUE(GetMenuItemCount(bar) == initial);
  EXPECT_TRUE(quality.selected() == remote_desktop::Quality::kAuto);
  std::puts("PASS four quality modes, language refresh and legacy menu");
  GetMenuStringW(bar, 703, text, 64, MF_BYCOMMAND);
  EXPECT_TRUE(std::wstring(text) == L"640 × 480");
  EXPECT_TRUE(GetMenuItemCount(menu) == 2);
  EXPECT_TRUE(GetMenuState(menu, 1, MF_BYPOSITION) & MF_CHECKED);
  SendMessageW(window, WM_COMMAND, GetMenuItemID(menu, 0), 0);
  const int last = GetMenuItemCount(bar) - 1;
  GetMenuStringW(bar, last, text, 64, MF_BYPOSITION);
  EXPECT_TRUE(std::wstring(text) == remote_desktop::l10n::Wide(
                                        remote_desktop::l10n::Id::kDisconnect));
  SendMessageW(window, WM_COMMAND, GetMenuItemID(bar, last), 0);
}
#else
GtkWidget* Child(GtkWidget* parent, unsigned index) {
  GList* children = gtk_container_get_children(GTK_CONTAINER(parent));
  auto* item = GTK_WIDGET(g_list_nth_data(children, index));
  g_list_free(children);
  EXPECT_TRUE(item);
  return item;
}

GtkMenuItem* MenuItem(GtkWidget* bar, std::string_view label) {
  GList* entries = gtk_container_get_children(GTK_CONTAINER(bar));
  GtkMenuItem* found = nullptr;
  for (auto* entry = entries; entry; entry = entry->next) {
    auto* item = GTK_MENU_ITEM(entry->data);
    const char* name = gtk_menu_item_get_label(item);
    if (name && name == label) {
      found = item;
      break;
    }
  }
  g_list_free(entries);
  EXPECT_TRUE(found);
  return found;
}

void ChooseOtherDisplay() {
  GList* windows = gtk_window_list_toplevels();
  GtkWidget* bar = nullptr;
  for (GList* entry = windows; entry; entry = entry->next) {
    auto* box = gtk_bin_get_child(GTK_BIN(entry->data));
    if (box && GTK_IS_BOX(box) && GTK_IS_MENU_BAR(Child(box, 0))) {
      bar = Child(box, 0);
      break;
    }
  }
  g_list_free(windows);
  EXPECT_TRUE(bar);
  using remote_desktop::l10n::Id;
  using remote_desktop::l10n::Tr;
  EXPECT_TRUE(
      !gtk_widget_get_sensitive(GTK_WIDGET(MenuItem(bar, "640 × 480"))));
  auto* menu = gtk_menu_item_get_submenu(MenuItem(bar, Tr(Id::kDisplay)));
  EXPECT_TRUE(
      gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(Child(menu, 1))));
  gtk_menu_item_activate(GTK_MENU_ITEM(Child(menu, 0)));
  gtk_menu_item_activate(MenuItem(bar, Tr(Id::kDisconnect)));
}
#endif

void Verify() {
  bool ended = false;
  auto window = remote_desktop::CreateViewerWindow(
      base::BindRepeating([](bool* flag) { *flag = true; }, &ended), false);
  remoting::RemotingClient client(base::DoNothing(), window.get(), nullptr,
                                  nullptr);
  EXPECT_TRUE(window->Open(&client));
  client.SetDisplayChangedCallback(
      base::BindRepeating(&remote_desktop::ViewerWindow::OnDisplayChanged,
                          base::Unretained(window.get())));
  remoting::protocol::VideoLayout layout;
  layout.set_primary_screen_id(88);
  for (auto id : {17, 88}) {
    auto* track = layout.add_video_track();
    track->set_screen_id(id);
    track->set_media_stream_id(std::to_string(id));
  }
  auto& stub = static_cast<remoting::protocol::ClientStub&>(client);
  stub.SetVideoLayout(layout);
  window->Pump();
  EXPECT_TRUE(client.displays().selected() == 88);
  auto frame = window->AllocateFrame(webrtc::DesktopSize(640, 480));
  frame->SetFrameDataToBlack();
  window->DrawFrame(std::move(frame), base::DoNothing());
  ChooseOtherDisplay();
  EXPECT_TRUE(ended);
  window->Pump();
  EXPECT_TRUE(client.displays().selected() == 17 &&
              client.displays().stream() == "17");
  layout.mutable_video_track()->DeleteSubrange(0, 1);
  stub.SetVideoLayout(layout);
  window->Pump();
  EXPECT_TRUE(client.displays().selected() == 88);
  client.SetDisplayChangedCallback({});
  window->Detach();
}
}  // namespace

TEST(DisplayMenuTest, SelectionAndUnplug) {
  std::setbuf(stdout, nullptr);
  base::AtExitManager exit;
#if BUILDFLAG(IS_WIN)
  // Exercise the real menu without putting a window on the user's desktop.
  auto original = GetThreadDesktop(GetCurrentThreadId());
  auto desktop = CreateDesktopW(L"wRDDisplayMenuTest", nullptr, nullptr, 0,
                                GENERIC_ALL, nullptr);
  EXPECT_TRUE(desktop && SetThreadDesktop(desktop));
#endif
  Verify();
#if BUILDFLAG(IS_WIN)
  EXPECT_TRUE(SetThreadDesktop(original));
  EXPECT_TRUE(CloseDesktop(desktop));
#endif
  std::puts(
      "PASS native display menu, checked primary, select secondary and unplug");
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
