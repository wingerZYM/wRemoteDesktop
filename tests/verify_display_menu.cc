#include <cstdio>
#include <string>

#include "remote_desktop/app/l10n/language.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "build/build_config.h"
#include "remote_desktop/viewer/viewer_window.h"
#include "remoting/proto/control.pb.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "viewer_client.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#else
#include <gtk/gtk.h>
#endif

namespace {
#if BUILDFLAG(IS_WIN)
void ChooseOtherDisplay() {
  HWND window = FindWindowW(L"ChromiumRemoteDesktopViewer", nullptr);
  CHECK(window);
  HMENU menu = GetSubMenu(GetMenu(window), 0);
  wchar_t text[64]{};
  GetMenuStringW(GetMenu(window), 1, text, 64, MF_BYPOSITION);
  CHECK(std::wstring(text) == L"640 × 480");
  CHECK(GetMenuItemCount(menu) == 2);
  CHECK(GetMenuState(menu, 1, MF_BYPOSITION) & MF_CHECKED);
  SendMessageW(window, WM_COMMAND, GetMenuItemID(menu, 0), 0);
  HMENU bar = GetMenu(window);
  const int last = GetMenuItemCount(bar) - 1;
  GetMenuStringW(bar, last, text, 64, MF_BYPOSITION);
  CHECK(std::wstring(text) == remote_desktop::l10n::Wide(remote_desktop::l10n::Id::kDisconnect));
  SendMessageW(window, WM_COMMAND, GetMenuItemID(bar, last), 0);
}
#else
GtkWidget* Child(GtkWidget* parent, unsigned index) {
  GList* children = gtk_container_get_children(GTK_CONTAINER(parent));
  auto* item = GTK_WIDGET(g_list_nth_data(children, index));
  g_list_free(children);
  CHECK(item);
  return item;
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
  CHECK(bar);
  CHECK(std::string(gtk_menu_item_get_label(GTK_MENU_ITEM(Child(bar, 1)))) == "640 × 480");
  auto* menu = gtk_menu_item_get_submenu(GTK_MENU_ITEM(Child(bar, 0)));
  CHECK(gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(Child(menu, 1))));
  gtk_menu_item_activate(GTK_MENU_ITEM(Child(menu, 0)));
  auto* disconnect = GTK_MENU_ITEM(Child(bar, 4));
  CHECK(std::string(gtk_menu_item_get_label(disconnect)) ==
        remote_desktop::l10n::Tr(remote_desktop::l10n::Id::kDisconnect));
  gtk_menu_item_activate(disconnect);
}
#endif

void Verify() {
  bool ended = false;
  auto window = remote_desktop::CreateViewerWindow(
      base::BindRepeating([](bool* flag) { *flag = true; }, &ended), false);
  remoting::RemotingClient client(base::DoNothing(), window.get(), nullptr, nullptr);
  CHECK(window->Open(&client));
  client.SetDisplayChangedCallback(base::BindRepeating(
      &remote_desktop::ViewerWindow::OnDisplayChanged, base::Unretained(window.get())));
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
  CHECK(client.displays().selected() == 88);
  auto frame = window->AllocateFrame(webrtc::DesktopSize(640, 480));
  frame->SetFrameDataToBlack();
  window->DrawFrame(std::move(frame), base::DoNothing());
  ChooseOtherDisplay();
  CHECK(ended);
  window->Pump();
  CHECK(client.displays().selected() == 17 && client.displays().stream() == "17");
  layout.mutable_video_track()->DeleteSubrange(0, 1);
  stub.SetVideoLayout(layout);
  window->Pump();
  CHECK(client.displays().selected() == 88);
  client.SetDisplayChangedCallback({});
  window->Detach();
}
}  // namespace

int main(int argc, char** argv) {
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
#if BUILDFLAG(IS_WIN)
  // Exercise the real menu without putting a window on the user's desktop.
  auto original = GetThreadDesktop(GetCurrentThreadId());
  auto desktop = CreateDesktopW(L"wRDDisplayMenuTest", nullptr, nullptr, 0,
                                GENERIC_ALL, nullptr);
  CHECK(desktop && SetThreadDesktop(desktop));
#endif
  Verify();
#if BUILDFLAG(IS_WIN)
  CHECK(SetThreadDesktop(original));
  CHECK(CloseDesktop(desktop));
#endif
  std::puts("PASS native display menu, checked primary, select secondary and unplug");
}
