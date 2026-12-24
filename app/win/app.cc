#include <windows.h>
#include <winsock2.h>

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <string>

#include "base/at_exit.h"
#include "base/auto_reset.h"
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/process/process_info.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/win/scoped_com_initializer.h"
#include "base/win/scoped_handle.h"
#include "remote_desktop/app/host_launcher.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/app/support/ui.h"
#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/app/win/app_ids.h"
#include "remote_desktop/app/win/launcher_view.h"
#include "remote_desktop/shared/product_version.h"
#include "remote_desktop/shared/runtime.h"
#ifdef WRD_WINDOWS_HARDWARE_ENCODING
#include "remote_desktop/host/win/h264/rate_control.h"  // nogncheck: Windows Host only.
#endif
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/editor.h"
#include "remote_desktop/host/host.h"  // nogncheck: fixture supplies its own session backend.
#include "remoting/host/win/input_extra_info.h"  // nogncheck: fixture supplies its own session backend.
#include "remote_desktop/viewer/viewer.h"  // nogncheck: fixture supplies its own session backend.

namespace loc = remote_desktop::l10n;
namespace prefs = remote_desktop::prefs;
using loc::Id;
using loc::Wide;

namespace {
enum class Role { kHost, kViewer };
constexpr char kRoleSwitch[] = "role";
const char* RoleName(Role role) {
  return role == Role::kHost ? "host" : "viewer";
}
// Private dialog result; the window is destroyed before the next one opens.
constexpr INT_PTR kChangeRole = 10;
constexpr UINT_PTR kCopyFeedbackTimer = 2;
using remote_desktop::HostLauncher;
using remote_desktop::kSignalingConfigSwitch;
using remote_desktop::kSignalingServerSwitch;
using remote_desktop::ViewerLauncher;
using Handle = base::win::ScopedHandle;

bool MakePipe(Handle& read, Handle& write, bool inherit_read) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE r, w;
  if (!CreatePipe(&r, &w, &sa, 0)) {
    return false;
  }
  read.Set(r);
  write.Set(w);
  return SetHandleInformation(inherit_read ? w : r, HANDLE_FLAG_INHERIT, 0);
}

std::string ReadInvitation() {
  std::string input;
  char c;
  DWORD n;
  while (input.size() <= 512 &&
         ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &n, nullptr) &&
         n == 1) {
    if (c == '\n') {
      return input;
    }
    input.push_back(c);
  }
  return {};
}

class App {
 public:
  App(Role role, bool can_switch, loc::Message status)
      : is_host_(role == Role::kHost),
        can_switch_(can_switch),
        status_(std::move(status)) {}
  const loc::Message& status() const { return status_; }
  ~App() { prefs::SetActions({}); remote_desktop::support::CloseWinWindows(hwnd_); }
  INT_PTR Show(HINSTANCE module, RECT* bounds) {
    bounds_ = bounds;
    // Both dialogs stay responsive while a session is running. DialogBox's
    // private loop only handles navigation for the launcher itself.
    HWND launcher = CreateDialogParamW(
        module, MAKEINTRESOURCEW(is_host_ ? IDD_APP : IDD_HOME), nullptr,
        Dialog, reinterpret_cast<LPARAM>(this));
    if (!launcher) {
      return -1;
    }
    ShowWindow(launcher, SW_SHOWNORMAL);
    MSG message;
    while (!finished_) {
      const int result = GetMessageW(&message, nullptr, 0, 0);
      if (result <= 0) {
        close_result_ = result;
        break;
      }
      if (!remote_desktop::support::DispatchWinSettingsMessage(&message) &&
          !IsDialogMessageW(launcher, &message)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
    }
    DestroyWindow(launcher);
    return close_result_;
  }

 private:
  static LRESULT CALLBACK LocalButton(HWND button,
                                      UINT msg,
                                      WPARAM wp,
                                      LPARAM lp,
                                      UINT_PTR,
                                      DWORD_PTR data) {
    auto* self = reinterpret_cast<App*>(data);
    // Claim Enter on these buttons so IsDialogMessage does not convert it to
    // an anonymous WM_COMMAND before we can check the source of the key.
    if (msg == WM_GETDLGCODE && wp == VK_RETURN) {
      return DefSubclassProc(button, msg, wp, lp) | DLGC_WANTMESSAGE;
    }
    const bool key = (msg == WM_KEYDOWN || msg == WM_KEYUP) &&
                     (wp == VK_SPACE || wp == VK_RETURN);
    if (msg != WM_LBUTTONUP && !key) {
      return DefSubclassProc(button, msg, wp, lp);
    }

    INPUT_MESSAGE_SOURCE source{};
    const bool local =
        GetMessageExtraInfo() != remoting::kCrdInputExtraInfo &&
        GetCurrentInputMessageSource(&source) &&
        source.originId == IMO_HARDWARE;
    // BN_CLICKED is synchronous. Keep the verified source only for this
    // dispatch; the command handler consumes it before opening a modal dialog.
    base::AutoReset<HWND> activation(&self->local_button_,
                                     local ? button : nullptr);
    if (key && wp == VK_RETURN) {
      if (msg == WM_KEYUP) {
        SendMessageW(button, BM_CLICK, 0, 0);
      }
      return 0;
    }
    return DefSubclassProc(button, msg, wp, lp);
  }

  bool TakeLocalClick(int id, LPARAM control) {
    HWND button = GetDlgItem(hwnd_, id);
    if (!button || reinterpret_cast<HWND>(control) != button ||
        !IsWindowEnabled(button)) {
      return false;
    }
    if (local_button_ != button) {
      Text(id == IDC_SEND_FILE
               ? (host_.unread().has_value() ? Id::kChatLocalOnly
                                             : Id::kSendLocalOnly)
           : id == IDC_SHARE_AUDIO ? Id::kAudioLocalOnly
                                   : Id::kGrantLocalOnly);
      return false;
    }
    local_button_ = nullptr;
    return true;
  }
  static INT_PTR CALLBACK Dialog(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (msg == WM_INITDIALOG) {
      self = reinterpret_cast<App*>(lp);
      SetWindowLongPtrW(hwnd, DWLP_USER, lp);
      self->hwnd_ = hwnd;
      prefs::SetActions([self, hwnd] {
        prefs::Actions actions;
        if (self->is_host_ && self->process_.IsValid()) {
          const bool sharing = self->host_.connected();
          const int control = sharing ? IDC_SHARE_AUDIO : IDC_TOGETHER;
          actions.push_back(prefs::FocusAction(
              sharing ? Id::kShareSystemAudio : Id::kTogether,
              IsWindowEnabled(GetDlgItem(hwnd, control)),
              IsDlgButtonChecked(hwnd, control) == BST_CHECKED,
              [self, hwnd, control] {
                self->options_expanded_ = true;
                self->LayoutOptions();
                PostMessageW(hwnd, WM_NEXTDLGCTL,
                             reinterpret_cast<WPARAM>(GetDlgItem(hwnd, control)), TRUE);
              }));
        }
        return actions;
      });
      if (self->is_host_ || !self->can_switch_) {
        remote_desktop::diagnostics::SetRole(self->is_host_);
      }
      self->view_.Init(hwnd, self->is_host_,
                       IsRectEmpty(self->bounds_) ? nullptr : self->bounds_);
      HICON icon =
          LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_LAUNCHER));
      SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
                   reinterpret_cast<LPARAM>(icon));
      SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
      if (self->is_host_) {
        self->LayoutOptions();
        for (int id : {IDC_SEND_FILE, IDC_RESTART_ADMIN, IDC_SHARE_AUDIO}) {
          SetWindowSubclass(GetDlgItem(hwnd, id), LocalButton, id,
                            reinterpret_cast<DWORD_PTR>(self));
        }
        self->elevated_ =
            base::GetCurrentProcessIntegrityLevel() == base::HIGH_INTEGRITY;
        if (self->elevated_) {
          SetDlgItemTextW(hwnd, IDC_RESTART_ADMIN, Wide(Id::kControlGranted));
          self->note_ = Id::kEndFullControl;
        }
      }
      SendDlgItemMessageW(hwnd, IDC_INVITATION, EM_SETLIMITTEXT, 512, 0);
      SetTimer(hwnd, 1, 120, nullptr);
      if (self->is_host_) {
        self->Start();
      } else {
        self->Text(self->status_);
      }
      self->RefreshLabels();
      return TRUE;
    }
    if (!self) {
      return FALSE;
    }
    switch (msg) {
      case WM_DESTROY:
        if (!IsIconic(hwnd)) {
          GetWindowRect(hwnd, self->bounds_);
        }
        break;
      case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        self->view_.Paint(dc);
        EndPaint(hwnd, &ps);
        return TRUE;
      }
      case WM_ERASEBKGND:
        SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, TRUE);
        return TRUE;
      case WM_PRINTCLIENT:
        self->view_.Paint(reinterpret_cast<HDC>(wp));
        return TRUE;
      case WM_DRAWITEM:
        return self->view_.DrawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLOREDIT:
      case WM_CTLCOLORBTN:
        return reinterpret_cast<INT_PTR>(self->view_.ControlColor(
            reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp)));
      case WM_NCHITTEST:
        if (self->view_.IsCaption({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
          SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, HTCAPTION);
          return TRUE;
        }
        break;
      case WM_DPICHANGED:
        self->view_.ChangeDpi(HIWORD(wp), *reinterpret_cast<const RECT*>(lp));
        return TRUE;
      case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU && (!lp || lp == 's' || lp == 'S')) {
          self->view_.OpenSettings();
          return TRUE;
        }
        break;
    }
    if (msg == WM_TIMER) {
      if (wp == kCopyFeedbackTimer) {
        KillTimer(hwnd, kCopyFeedbackTimer);
        SetDlgItemTextW(hwnd, IDC_PRIMARY, Wide(Id::kCopyCode));
        return TRUE;
      }
      loc::RefreshLanguage();
      if (self->preference_ != loc::Preference() ||
          self->language_ != loc::EffectiveLanguage()) {
        self->RefreshLabels();
      }
      self->Poll();
      return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
      self->Close();
      return TRUE;
    }
    if (msg != WM_COMMAND) {
      return FALSE;
    }
    if (remote_desktop::support::HandleWinCommand(hwnd, LOWORD(wp))) {
      return TRUE;
    }
    switch (LOWORD(wp)) {
      case IDC_GENERATE:
        if (!self->is_host_ && !self->process_.IsValid() && self->can_switch_) {
          self->Finish(kChangeRole);
        }
        break;
      case IDC_ROLE_BACK:
        if (self->is_host_) {
          self->close_result_ = self->can_switch_ ? kChangeRole : 0;
          self->Close();
        }
        break;
      case IDC_CONNECTION_INFO:
        remote_desktop::support::HandleWinCommand(
            hwnd, static_cast<unsigned>(
                      remote_desktop::support::Command::kConnection));
        break;
      case IDC_SETTINGS:
        self->view_.OpenSettings();
        break;
      case IDC_SHOW_DESKTOP:
      case IDC_VIEWER_CHAT:
        if (HWND desktop = self->ViewerWindow()) {
          if (IsIconic(desktop)) {
            ShowWindowAsync(desktop, SW_RESTORE);
          }
          SetForegroundWindow(desktop);
          if (LOWORD(wp) == IDC_VIEWER_CHAT) {
            PostMessageW(desktop, WM_COMMAND, IDM_WRD_VIEWER_CHAT, 0);
          }
        }
        break;
      case IDC_MINIMIZE:
        ShowWindow(hwnd, SW_MINIMIZE);
        break;
      case IDC_CLOSE_HOST:
        self->Close();
        break;
      case IDC_SHARE_AUDIO:
        if (HIWORD(wp) == BN_CLICKED &&
            self->TakeLocalClick(IDC_SHARE_AUDIO, lp)) {
          const bool enable =
              IsDlgButtonChecked(hwnd, IDC_SHARE_AUDIO) != BST_CHECKED;
          const char command = enable ? remote_desktop::kEnableAudioCommand
                                      : remote_desktop::kDisableAudioCommand;
          DWORD written = 0;
          if (WriteFile(self->input_.get(), &command, 1, &written, nullptr) &&
              written == 1) {
            self->audio_pending_ = true;
          } else {
            self->Text(Id::kDisconnected);
          }
          self->Buttons();
        }
        break;
      case IDC_OPTIONS:
        if (self->is_host_) {
          self->options_expanded_ = !self->options_expanded_;
          self->LayoutOptions();
        }
        break;
      case IDC_SEND_FILE:
        if (HIWORD(wp) == BN_CLICKED &&
            self->TakeLocalClick(IDC_SEND_FILE, lp)) {
          DWORD written;
          char command = self->host_.unread().has_value()
                             ? remote_desktop::kOpenChatCommand
                             : remote_desktop::kSendFileCommand;
          // The session handles this local click asynchronously on its own
          // UI thread. Give only that child permission to activate its panel.
          if (command == remote_desktop::kOpenChatCommand &&
              self->process_.IsValid()) {
            AllowSetForegroundWindow(self->process_.Pid());
          }
          if (WriteFile(self->input_.get(), &command, 1, &written, nullptr) &&
              written == 1) {
            if (!self->host_.unread().has_value()) {
              self->file_ready_ = false;
            }
            self->Buttons();
          } else {
            self->Text(Id::kDisconnectedFile);
          }
        }
        break;
      case IDC_RESTART_ADMIN:
        if (self->is_host_ && HIWORD(wp) == BN_CLICKED &&
            self->TakeLocalClick(IDC_RESTART_ADMIN, lp)) {
          self->RestartAsAdmin();
        }
        break;
      case IDC_INVITATION:
        if (!self->is_host_ &&
            (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)) {
          self->view_.FocusChanged(HIWORD(wp) == EN_SETFOCUS);
        }
        if (HIWORD(wp) == EN_CHANGE) {
          if (!self->is_host_ && self->launcher_.input_enabled()) {
            self->launcher_.InputChanged(self->InvitationText());
            if (self->status_.id != Id::kSaveUnconfirmed)
              self->Text(self->launcher_.message());
          }
          self->Buttons();
        }
        break;
      case IDOK:
      case IDC_PRIMARY:
        if (!IsWindowEnabled(GetDlgItem(hwnd, IDC_PRIMARY))) {
          break;
        }
        if (self->is_host_) {
          if (self->CopyCode()) {
            SetDlgItemTextW(hwnd, IDC_PRIMARY, Wide(Id::kCopiedCode));
            SetTimer(hwnd, kCopyFeedbackTimer, 2000, nullptr);
          } else {
            SetFocus(GetDlgItem(hwnd, IDC_INVITATION));
            SendDlgItemMessageW(hwnd, IDC_INVITATION, EM_SETSEL, 0, -1);
          }
        } else if (self->process_.IsValid()) {
          if (self->launcher_.Stop()) {
            self->BeginStop();
          }
        } else {
          self->Start();
        }
        break;
      case IDC_TOGETHER:
        if (self->process_.IsValid() &&
            (MessageBoxW(hwnd, Wide(Id::kPrefRenew), Wide(Id::kSettings),
                         MB_YESNO | MB_DEFBUTTON2) != IDYES ||
             !self->process_.IsValid() || !self->is_host_ || self->host_.connected() ||
             self->host_.requested() || self->host_.stopping())) {
          CheckDlgButton(hwnd, IDC_TOGETHER, IsDlgButtonChecked(hwnd, IDC_TOGETHER) == BST_CHECKED
                                              ? BST_UNCHECKED : BST_CHECKED);
          break;
        }
        [[fallthrough]];
      case IDC_RENEW:
        if (self->is_host_ && !self->host_.requested() &&
            !self->host_.stopping()) {
          if (self->process_.IsValid()) {
            self->Stop(HostLauncher::AfterStop::kRenew);
          } else {
            self->Start();
          }
        }
        break;
      default:
        return FALSE;
    }
    return TRUE;
  }
  void Text(loc::Message message) {
    status_ = std::move(message);
    UpdateView();
    const auto text = is_host_ && status_.id == Id::kCodeExpires
                          ? std::string(loc::Tr(Id::kWaitingForPeer))
                          : status_.Render();
    SetDlgItemTextW(hwnd_, IDC_STATUS, base::UTF8ToWide(text).c_str());
  }
  bool CopyCode() {
    const std::wstring text = base::UTF8ToWide(host_.code());
    if (text.empty() || !OpenClipboard(hwnd_)) {
      return false;
    }
    HGLOBAL data =
        GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    bool copied = false;
    if (data) {
      auto* dest = static_cast<wchar_t*>(GlobalLock(data));
      if (dest) {
        std::copy_n(text.c_str(), text.size() + 1, dest);
        GlobalUnlock(data);
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
      }
      if (!copied) {
        GlobalFree(data);
      }
    }
    CloseClipboard();
    return copied;
  }
  void LabelOptions() {
    std::wstring label(options_expanded_ ? L"▾  " : L"▸  ");
    label += Wide(Id::kAssistanceOptions);
    SetDlgItemTextW(hwnd_, IDC_OPTIONS, label.c_str());
  }
  void LayoutOptions() {
    LabelOptions();
    UpdateView();
  }
  void UpdateView() {
    using Page = remote_desktop::LauncherView::Page;
    Page page = Page::kHome;
    if (is_host_) {
      page = host_.connected()   ? Page::kSharing
             : host_.requested() ? Page::kRequest
                                 : Page::kCode;
    } else if (!launcher_.input_enabled()) {
      page = launcher_.message().id == Id::kFirstFrame ? Page::kHelping
                                                       : Page::kConnecting;
    }
    view_.Update(page, status_.id, options_expanded_,
                 note_ != Id::kElevationNote);
  }
  void SetNote(Id id) {
    note_ = id;
    SetDlgItemTextW(hwnd_, IDC_ADMIN_NOTE, Wide(note_));
    LayoutOptions();
  }
  void RefreshLabels() {
    language_ = loc::EffectiveLanguage();
    preference_ = loc::Preference();
    HMENU bar = view_.menu();
    HMENU settings = GetSubMenu(bar, 0);
    remote_desktop::support::AppendWinMenu(settings);
    remote_desktop::support::RefreshWinMenu(settings);
    static_assert(IDM_PREFERENCES == static_cast<int>(remote_desktop::support::Command::kPreferences));
    const auto rename = [](HMENU menu, UINT position, Id text) {
      MENUITEMINFOW info{sizeof(info)};
      info.fMask = MIIM_STRING;
      info.dwTypeData = const_cast<wchar_t*>(Wide(text));
      SetMenuItemInfoW(menu, position, TRUE, &info);
    };
    rename(bar, 0, Id::kAppMenu);
    view_.RefreshLabels();
    last_seconds_ = -1;
    SetWindowTextW(
        hwnd_,
        is_host_
            ? (std::wstring(L"wRemoteDesktop · ") + Wide(Id::kGetHelp)).c_str()
            : L"wRemoteDesktop");
    if (is_host_) {
      LayoutOptions();
      SetDlgItemTextW(hwnd_, IDC_PRIMARY, Wide(Id::kCopyCode));
      SetDlgItemTextW(hwnd_, IDC_SHARE_AUDIO, Wide(Id::kShareSystemAudio));
      SetDlgItemTextW(hwnd_, IDC_TOGETHER, Wide(Id::kTogether));
      SetDlgItemTextW(hwnd_, IDC_RESTART_ADMIN,
                      Wide(elevated_ ? Id::kControlGranted : Id::kFullControl));
      SetDlgItemTextW(hwnd_, IDC_ADMIN_NOTE, Wide(note_));
      RefreshChat();
    } else {
      EnableWindow(GetDlgItem(hwnd_, IDC_GENERATE), can_switch_);
    }
    Text(status_);
    Buttons();
  }
  HWND ViewerWindow() const {
    if (is_host_ || !process_.IsValid() || launcher_.stopping() ||
        launcher_.message().id != Id::kFirstFrame) {
      return nullptr;
    }
    // Another instance can be assisting a different computer on this desktop.
    HWND window = nullptr;
    while ((window = FindWindowExW(nullptr, window, WRD_VIEWER_WINDOW_CLASS,
                                   nullptr))) {
      DWORD pid = 0;
      GetWindowThreadProcessId(window, &pid);
      if (pid == process_.Pid()) {
        return window;
      }
    }
    return nullptr;
  }
  void RefreshChat() {
    std::wstring title =
        host_.unread() ? base::UTF8ToWide(host_.ChatLabel())
                       : Wide(file_ready_ ? Id::kSendFileToPeer : Id::kChat);
    SetDlgItemTextW(hwnd_, IDC_SEND_FILE, title.c_str());
  }
  void Finish(INT_PTR result) {
    close_result_ = result;
    finished_ = true;
    // A synchronous close can arrive inside GetMessage.
    PostMessageW(hwnd_, WM_NULL, 0, 0);
  }
  void Close() {
    closing_ = true;
    if (process_.IsValid()) {
      Stop();
    } else {
      Finish(close_result_);
    }
  }
  void RestartAsAdmin() {
    if (elevated_ || elevating_ || host_.stopping() || closing_) {
      return;
    }
    base::FilePath executable;
    if (!base::PathService::Get(base::FILE_EXE, &executable)) {
      SetNote(Id::kHostPathMissing);
      return;
    }
    base::CommandLine command(executable);
    command.AppendSwitchASCII(kRoleSwitch, RoleName(Role::kHost));
    const auto& source = *base::CommandLine::ForCurrentProcess();
    if (source.HasSwitch(kSignalingServerSwitch)) {
      command.CopySwitchesFrom(source, {kSignalingServerSwitch});
    } else if (source.HasSwitch(kSignalingConfigSwitch)) {
      auto profile = source.GetSwitchValuePath(kSignalingConfigSwitch);
      if (!profile.empty()) {
        profile = base::MakeAbsoluteFilePath(profile);
      }
      if (profile.empty()) {
        SetNote(Id::kConfigPathMissing);
        return;
      }
      command.AppendSwitchPath(kSignalingConfigSwitch, profile);
    }
    elevating_ = true;
    Buttons();
    base::win::ScopedCOMInitializer com;
    base::LaunchOptions options;
    options.elevated = true;  // ShellExecuteEx with the Windows "runas" verb.
    base::Process replacement = base::LaunchProcess(command, options);
    elevating_ = false;
    if (!replacement.IsValid()) {
      SetNote(Id::kGrantIncomplete);
      Buttons();
      return;
    }
    Close();  // Normal shutdown disconnects the Viewer and revokes the lease.
  }
  void Buttons() {
    if (is_host_) {
      SetDlgItemTextW(hwnd_, IDC_ROLE_BACK,
                      Wide(host_.connected()    ? Id::kStopSharing
                           : process_.IsValid() ? Id::kEndWait
                           : can_switch_        ? Id::kReturnHome
                                                : Id::kCloseWindow));
      EnableWindow(GetDlgItem(hwnd_, IDC_ROLE_BACK), !closing_);
      EnableWindow(GetDlgItem(hwnd_, IDC_PRIMARY), host_.copy_enabled());
      EnableWindow(GetDlgItem(hwnd_, IDC_SHARE_AUDIO),
                   audio_available_ && !audio_pending_ && host_.connected() &&
                       !host_.stopping() && !closing_);
      EnableWindow(GetDlgItem(hwnd_, IDC_SEND_FILE),
                   host_.connected() && (file_ready_ || host_.unread()) &&
                       !host_.stopping() && !closing_ && !elevating_);
      EnableWindow(GetDlgItem(hwnd_, IDC_RESTART_ADMIN),
                   !elevated_ && !elevating_ && !host_.stopping() && !closing_);
      EnableWindow(GetDlgItem(hwnd_, IDC_RENEW),
                   !host_.requested() && !host_.stopping());
      EnableWindow(GetDlgItem(hwnd_, IDC_TOGETHER),
                   !host_.requested() && !host_.stopping());
    } else {
      const auto label = launcher_.input_enabled() ? Id::kConnectPeer
                                                   : launcher_.button_label();
      SetDlgItemTextW(hwnd_, IDC_PRIMARY, Wide(label));
      EnableWindow(GetDlgItem(hwnd_, IDC_PRIMARY), launcher_.button_enabled());
      SendDlgItemMessageW(hwnd_, IDC_INVITATION, EM_SETREADONLY,
                          !launcher_.input_enabled(), 0);
    }
  }
  std::string InvitationText() const {
    wchar_t text[514]{};
    GetDlgItemTextW(hwnd_, IDC_INVITATION, text, 514);
    return base::WideToUTF8(text);
  }
  void LaunchFailed(Id reason) {
    if (is_host_) {
      host_.LaunchFailed(attempt_, reason);
    } else {
      launcher_.LaunchFailed(attempt_, reason);
    }
    Text(reason);
    Buttons();
  }
  void Start() {
    file_ready_ = false;
    shared_since_ = {};
    pending_.clear();
    std::string invitation;
    if (is_host_) {
      const auto started = host_.Start();
      if (!started) {
        return;
      }
      attempt_ = *started;
      KillTimer(hwnd_, kCopyFeedbackTimer);
      SetDlgItemTextW(hwnd_, IDC_PRIMARY, Wide(Id::kCopyCode));
      SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
      RefreshChat();
    } else {
      invitation = InvitationText();
      launcher_.InputChanged(invitation);
      const auto started = launcher_.Start();
      if (!started) {
        Text(launcher_.message());
        return;
      }
      attempt_ = *started;
    }
    Text(is_host_ ? loc::Message(host_.status()) : launcher_.message());
    Handle child_in, child_out;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle nul(CreateFileW(L"NUL", GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr));
    job_.Set(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!nul.is_valid() || !job_.is_valid() ||
        !SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation,
                                 &limits, sizeof(limits)) ||
        !MakePipe(child_in, input_, true) ||
        !MakePipe(output_, child_out, false)) {
      LaunchFailed(Id::kCreateFailed);
      return;
    }
    base::CommandLine command(
        base::CommandLine::ForCurrentProcess()->GetProgram());
    command.AppendSwitch("desktop-session");
    command.AppendSwitchASCII(kRoleSwitch,
                              RoleName(is_host_ ? Role::kHost : Role::kViewer));
    command.CopySwitchesFrom(*base::CommandLine::ForCurrentProcess(),
                             {kSignalingServerSwitch, kSignalingConfigSwitch});
    remote_desktop::AppendSessionVideoSwitches(
        *base::CommandLine::ForCurrentProcess(), is_host_, command);
    if (!is_host_) {
      command.CopySwitchesFrom(
          *base::CommandLine::ForCurrentProcess(),
          {"render-log", "viewer-renderer", "viewer-video-codec"});
    }
    if (is_host_ && IsDlgButtonChecked(hwnd_, IDC_TOGETHER) == BST_CHECKED) {
      command.AppendSwitch("simultaneous-input");
    }
    base::LaunchOptions options;
    options.job_handle = job_.get();
    options.stdin_handle = child_in.get();
    options.stdout_handle = child_out.get();
    options.stderr_handle = nul.get();
    options.handles_to_inherit = {child_in.get(), child_out.get(), nul.get()};
    process_ = base::LaunchProcess(command, options);
    if (!process_.IsValid()) {
      LaunchFailed(Id::kLaunchFailed);
      return;
    }
    deadline_ =
        base::TimeTicks::Now() +
        base::Seconds(is_host_ ? 60 : ViewerLauncher::kStartupTimeoutSeconds);
    if (!is_host_) {
      invitation += '\n';
      DWORD n;
      if (!WriteFile(input_.get(), invitation.data(),
                     static_cast<DWORD>(invitation.size()), &n, nullptr) ||
          n != invitation.size()) {
        Stop();
      }
    }
    Buttons();
  }
  bool Stopping() const {
    return is_host_ ? host_.stopping() : launcher_.stopping();
  }
  void Stop(HostLauncher::AfterStop after = HostLauncher::AfterStop::kEnd) {
    if (is_host_ ? host_.Stop(after)
                 : launcher_.Stop(ViewerLauncher::StopReason::kSessionError)) {
      BeginStop();
    }
  }
  void BeginStop() {
    if (is_host_) {
      SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
    }
    input_.Close();
    deadline_ = base::TimeTicks::Now() + base::Seconds(8);
    Text(is_host_ ? loc::Message(host_.status()) : launcher_.message());
    Buttons();
  }
  void Event(std::string_view line) {
    if (Stopping() && !line.starts_with("UPLOAD_")) {
      return;
    }
    if (line.starts_with("AUDIO_")) {
      if (line == "AUDIO_READY") {
        audio_available_ = true;
      } else if (line == "AUDIO_UNAVAILABLE") {
        audio_available_ = false;
        SetNote(Id::kAudioUnavailable);
      } else {
        audio_pending_ = false;
        CheckDlgButton(hwnd_, IDC_SHARE_AUDIO,
                       line == "AUDIO_ON" ? BST_CHECKED : BST_UNCHECKED);
        if (line == "AUDIO_ERROR") {
          SetNote(Id::kAudioFailed);
        } else if (note_ == Id::kAudioFailed) {
          SetNote(elevated_ ? Id::kEndFullControl : Id::kElevationNote);
        }
      }
      Buttons();
      return;
    }
    if (line.starts_with("ICE_SELECTED ")) {
      auto path = base::CommandLine::ForCurrentProcess()->GetSwitchValuePath(
          "route-log");
      if (!path.empty()) {
        base::File log(path,
                       base::File::FLAG_OPEN_ALWAYS | base::File::FLAG_APPEND);
        log.WriteAtCurrentPosAndCheck(
            base::as_byte_span(std::string(line) + "\n"));
      }
      return;
    }
    if (!is_host_ && launcher_.OnLine(attempt_, line)) {
      if (launcher_.stopping()) {
        BeginStop();
        return;
      }
      deadline_ = {};
      if (launcher_.message().id == Id::kFirstFrame) {
        shared_since_ = base::TimeTicks::Now();
      }
      if (launcher_.connected()) {
        SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
      }
      Text(launcher_.message());
      Buttons();
      return;
    }
    const bool was_requested = host_.requested();
    const bool was_connected = host_.connected();
    if (is_host_ && host_.OnLine(attempt_, line)) {
      if (was_requested != host_.requested() ||
          was_connected != host_.connected()) {
        LayoutOptions();
        if (host_.connected()) {
          shared_since_ = base::TimeTicks::Now();
        }
      }
      if (line.starts_with("CHAT_READY ") || line == "CHAT_OFF" ||
          line == "DISCONNECTED") {
        if (line == "DISCONNECTED") {
          file_ready_ = false;
          deadline_ = {};
          SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
        }
      } else {
        if (host_.awaiting_claim(attempt_) && line.starts_with("READY ")) {
          SetDlgItemTextW(
              hwnd_, IDC_INVITATION,
              base::UTF8ToWide(remote_desktop::DisplaySupportCode(host_.code()))
                  .c_str());
          deadline_ =
              base::TimeTicks::Now() +
              base::Seconds(remote_desktop::kSupportCodeLifetimeSeconds);
          if (GetFocus() == GetDlgItem(hwnd_, IDC_INVITATION)) {
            EnableWindow(GetDlgItem(hwnd_, IDC_PRIMARY), TRUE);
            SetFocus(GetDlgItem(hwnd_, IDC_PRIMARY));
          }
        } else if (!host_.awaiting_claim(attempt_)) {
          SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
          deadline_ = {};
        }
        Text(host_.status());
      }
      RefreshChat();
    } else if (line == "HOST_FILE_READY" || line == "HOST_FILE_OFF") {
      file_ready_ = line == "HOST_FILE_READY";
      RefreshChat();
    } else if (line == "UPLOAD_SENT") {
      Text(Id::kFileSent);
    } else if (line == "UPLOAD_SAVED") {
      Text(Id::kFileReceived);
    } else if (line == "UPLOAD_CANCELED") {
      Text(Id::kFileCanceled);
    } else if (line == "UPLOAD_UNCONFIRMED") {
      Text(Id::kSaveUnconfirmed);
    } else if (line == "UPLOAD_READ_FAILED") {
      Text(Id::kReadFailed);
    } else if (line == "UPLOAD_WRITE_FAILED") {
      Text(Id::kWriteFailed);
    } else if (line == "UPLOAD_SAVE_FAILED") {
      Text(Id::kSaveFailed);
    } else if (line == "UPLOAD_ERROR") {
      Text(Id::kFileFailed);
    } else if (line == "UPLOAD_DISCONNECTED") {
      Text(Id::kFileDisconnected);
    }
    Buttons();
  }
  void Poll() {
    if (!process_.IsValid()) {
      return;
    }
    int code = 0;
    const bool exited =
        process_.WaitForExitWithTimeout(base::TimeDelta(), &code);
    DWORD bytes = 0;
    while (PeekNamedPipe(output_.get(), nullptr, 0, nullptr, &bytes, nullptr) &&
           bytes) {
      char data[2048];
      DWORD n;
      if (!ReadFile(output_.get(), data, std::min<DWORD>(bytes, sizeof(data)),
                    &n, nullptr) ||
          !n) {
        break;
      }
      pending_.append(data, n);
      for (auto pos = pending_.find('\n'); pos != std::string::npos;
           pos = pending_.find('\n')) {
        Event(std::string_view(pending_).substr(0, pos));
        pending_.erase(0, pos + 1);
      }
      if (pending_.size() > 4096) {
        Stop(HostLauncher::AfterStop::kSessionError);
        break;
      }
    }
    if (exited) {
      process_.Close();
      last_seconds_ = -1;
      SetDlgItemTextW(hwnd_, IDC_EXPIRY, L"");
      if (is_host_) {
        audio_available_ = false;
        audio_pending_ = false;
        CheckDlgButton(hwnd_, IDC_SHARE_AUDIO, BST_UNCHECKED);
        if (note_ == Id::kAudioFailed || note_ == Id::kAudioUnavailable) {
          SetNote(elevated_ ? Id::kEndFullControl : Id::kElevationNote);
        }
      }
      file_ready_ = false;
      input_.Close();
      output_.Close();
      job_.Close();
      if (closing_) {
        if (is_host_) {
          host_.Finished(attempt_, code == 0);
          status_ = host_.status();
        } else {
          launcher_.Finished(attempt_, code == 0);
        }
        Finish(close_result_);
        return;
      }
      if (is_host_ && host_.requested()) {
        CheckDlgButton(hwnd_, IDC_TOGETHER, BST_UNCHECKED);
      }
      const bool completed_request =
          is_host_ && can_switch_ && host_.requested();
      const bool again = is_host_ && host_.Finished(attempt_, code == 0);
      if (is_host_) {
        LayoutOptions();
      }
      if (completed_request) {
        status_ = host_.status();
        Finish(kChangeRole);
        return;
      }
      const bool restore_focus = !is_host_ && launcher_.user_stopping();
      if (!is_host_) {
        launcher_.Finished(attempt_, code == 0);
      }
      if (is_host_) {
        SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
      }
      if (again) {
        Start();
      } else if (!is_host_) {
        Text(launcher_.message());
      } else {
        Text(host_.status());
        RefreshChat();
      }
      Buttons();
      if (restore_focus && GetActiveWindow() == hwnd_) {
        SetFocus(GetDlgItem(hwnd_, IDC_INVITATION));
      }
      return;
    }
    if (is_host_ || !shared_since_.is_null()) {
      int seconds = -1;
      const bool countdown = is_host_ && host_.awaiting_claim(attempt_);
      if (countdown && !deadline_.is_null()) {
        seconds = static_cast<int>(
            std::max<int64_t>(0, (deadline_ - base::TimeTicks::Now())
                                     .CeilToMultiple(base::Seconds(1))
                                     .InSeconds()));
      } else if (!shared_since_.is_null()) {
        seconds = static_cast<int>(
            (base::TimeTicks::Now() - shared_since_).InSeconds());
      }
      if (last_seconds_ != seconds) {
        last_seconds_ = seconds;
        std::wstring text;
        if (seconds >= 0) {
          const loc::Message timer(
              countdown ? Id::kCodeCountdown : Id::kSessionDuration,
              base::StringPrintf("%02d:%02d", seconds / 60, seconds % 60));
          text = base::UTF8ToWide(timer.Render());
        }
        SetDlgItemTextW(hwnd_, IDC_EXPIRY, text.c_str());
        if (!is_host_) {
          HWND desktop = ViewerWindow();
          const bool chat =
              desktop && GetMenuState(GetMenu(desktop), IDM_WRD_VIEWER_CHAT,
                                      MF_BYCOMMAND) != UINT(-1);
          EnableWindow(GetDlgItem(hwnd_, IDC_SHOW_DESKTOP), desktop != nullptr);
          EnableWindow(GetDlgItem(hwnd_, IDC_VIEWER_CHAT), chat);
        }
      }
    }
    if (!deadline_.is_null() && base::TimeTicks::Now() >= deadline_) {
      if (Stopping()) {
        job_.Close();
      } else {
        Stop(is_host_ && host_.awaiting_claim(attempt_)
                 ? HostLauncher::AfterStop::kExpired
                 : HostLauncher::AfterStop::kSessionError);
      }
    }
  }
  const bool is_host_;
  const bool can_switch_;
  INT_PTR close_result_ = 0;
  bool finished_ = false;
  int last_seconds_ = -1;
  loc::Language preference_ = loc::Language::kSystem;
  loc::Language language_ = loc::Language::kSystem;
  loc::Message status_{Id::kPreparing};
  Id note_ = Id::kElevationNote;
  HostLauncher host_;
  remote_desktop::LauncherView view_;
  RECT* bounds_ = nullptr;
  HWND hwnd_ = nullptr;
  Handle job_, input_, output_;
  base::Process process_;
  base::TimeTicks deadline_;
  base::TimeTicks shared_since_;
  bool file_ready_ = false;
  std::string pending_;
  ViewerLauncher launcher_;
  ViewerLauncher::Attempt attempt_ = 0;
  bool audio_available_ = false;
  bool audio_pending_ = false;
  bool options_expanded_ = false;
  HWND local_button_ = nullptr;
  bool elevated_ = false;
  bool elevating_ = false;
  bool closing_ = false;
};
}  // namespace

int WINAPI wWinMain(HINSTANCE module, HINSTANCE, wchar_t*, int) {
  base::AtExitManager exit;
  base::CommandLine::Init(0, nullptr);
  logging::LoggingSettings logging_settings;
  logging_settings.logging_dest = logging::LOG_NONE;
  logging::InitLogging(logging_settings);
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("version")) {
    base::RouteStdioToConsole(false);
    return remote_desktop::PrintProductVersion();
  }
  const auto& command = *base::CommandLine::ForCurrentProcess();
  const bool session = command.HasSwitch("desktop-session");
  const std::string name = command.GetSwitchValueASCII(kRoleSwitch);
  const bool role_given = command.HasSwitch(kRoleSwitch);
  if ((session || role_given) && name != "host" && name != "viewer") {
    return 2;
  }
  Role role = name == "host" ? Role::kHost : Role::kViewer;
  if (!session) {
    loc::Message status(Id::kEmpty);
    RECT bounds{};
    for (;;) {
      App app(role, !role_given, status);
      const INT_PTR result = app.Show(module, &bounds);
      if (result != kChangeRole) {
        return result < 0 ? 1 : 0;
      }
      status =
          role == Role::kHost ? app.status() : loc::Message(Id::kPreparing);
      role = role == Role::kHost ? Role::kViewer : Role::kHost;
    }
  }
#ifdef WRD_WINDOWS_HARDWARE_ENCODING
  if (role == Role::kHost) {
    remote_desktop::InitializeWindowsDesktopRateControl();
  }
#endif
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0 ||
      !remote_desktop::InitializeSessionIcu()) {
    return 2;
  }
  const int result = role == Role::kHost
                         ? remote_desktop::RunHost()
                         : remote_desktop::RunViewer(ReadInvitation());
  WSACleanup();
  return result;
}
