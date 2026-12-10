#include "remote_desktop/app/support/ui.h"
#include <windows.h>
#include <winsock2.h>
#include <algorithm>
#include <string>
#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/win/scoped_handle.h"
#include "remote_desktop/app/win/app_ids.h"
#include "remote_desktop/app/host_launcher.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/shared/product_version.h"
#include "remote_desktop/shared/win/accent_button.h"
#include "remote_desktop/shared/runtime.h"

#ifdef REMOTE_DESKTOP_HOST
#include <commctrl.h>
#include <windowsx.h>
#include "remote_desktop/app/win/host_launcher_view.h"
#include "base/auto_reset.h"
#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/process/process_info.h"
#include "base/win/scoped_com_initializer.h"
#ifdef WRD_WINDOWS_HARDWARE_ENCODING
#include "remote_desktop/host/win/h264/rate_control.h"  // nogncheck: Windows Host only.
#endif
#include "remote_desktop/host/host.h"  // nogncheck: Host binary only.
#include "remoting/host/win/input_extra_info.h"  // nogncheck: Host binary only.
#else
#include "remote_desktop/viewer/viewer.h"  // nogncheck: Viewer binary only.
#endif

#include "remote_desktop/app/l10n/language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Wide;

namespace {
#ifdef REMOTE_DESKTOP_HOST
constexpr bool kHost = true;
#else
constexpr bool kHost = false;
#endif
using remote_desktop::HostLauncher;
using remote_desktop::kSignalingConfigSwitch;
using remote_desktop::kSignalingServerSwitch;
using remote_desktop::ViewerLauncher;
using Handle = base::win::ScopedHandle;

bool MakePipe(Handle& read, Handle& write, bool inherit_read) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE r, w;
  if (!CreatePipe(&r, &w, &sa, 0))
    return false;
  read.Set(r);
  write.Set(w);
  return SetHandleInformation(inherit_read ? w : r, HANDLE_FLAG_INHERIT, 0);
}

#ifndef REMOTE_DESKTOP_HOST
std::string ReadInvitation() {
  std::string input;
  char c;
  DWORD n;
  while (input.size() <= 512 &&
         ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &n, nullptr) &&
         n == 1) {
    if (c == '\n')
      return input;
    input.push_back(c);
  }
  return {};
}
#endif

class App {
 public:
  ~App() {
    remote_desktop::support::CloseWinWindows(hwnd_);
    if (code_font_)
      DeleteObject(code_font_);
  }
  INT_PTR Show(HINSTANCE module) {
    return DialogBoxParamW(module, MAKEINTRESOURCEW(IDD_APP), nullptr, Dialog,
                           reinterpret_cast<LPARAM>(this));
  }

 private:
#ifdef REMOTE_DESKTOP_HOST
  static LRESULT CALLBACK LocalButton(HWND button, UINT msg, WPARAM wp,
                                      LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto* self = reinterpret_cast<App*>(data);
    // Claim Enter on these buttons so IsDialogMessage does not convert it to
    // an anonymous WM_COMMAND before we can check the source of the key.
    if (msg == WM_GETDLGCODE && wp == VK_RETURN)
      return DefSubclassProc(button, msg, wp, lp) | DLGC_WANTMESSAGE;
    const bool key = (msg == WM_KEYDOWN || msg == WM_KEYUP) &&
                     (wp == VK_SPACE || wp == VK_RETURN);
    if (msg != WM_LBUTTONUP && !key)
      return DefSubclassProc(button, msg, wp, lp);

    INPUT_MESSAGE_SOURCE source{};
    const bool local = GetMessageExtraInfo() != remoting::kCrdInputExtraInfo &&
                       GetCurrentInputMessageSource(&source) &&
                       source.originId == IMO_HARDWARE;
    // BN_CLICKED is synchronous. Keep the verified source only for this
    // dispatch; the command handler consumes it before opening a modal dialog.
    base::AutoReset<HWND> activation(&self->local_button_, local ? button : nullptr);
    if (key && wp == VK_RETURN) {
      if (msg == WM_KEYUP)
        SendMessageW(button, BM_CLICK, 0, 0);
      return 0;
    }
    return DefSubclassProc(button, msg, wp, lp);
  }

  bool TakeLocalClick(int id, LPARAM control) {
    HWND button = GetDlgItem(hwnd_, id);
    if (!button || reinterpret_cast<HWND>(control) != button || !IsWindowEnabled(button))
      return false;
    if (local_button_ != button) {
      Text(id == IDC_SEND_FILE
               ? (host_.unread().has_value() ? Id::kChatLocalOnly
                              : Id::kSendLocalOnly)
               : id == IDC_SHARE_AUDIO ? Id::kAudioLocalOnly : Id::kGrantLocalOnly);
      return false;
    }
    local_button_ = nullptr;
    return true;
  }
#endif
  static INT_PTR CALLBACK Dialog(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (!kHost && msg == WM_NOTIFY && remote_desktop::DrawAccentButton(hwnd, lp, IDC_PRIMARY, false))
      return TRUE;
    if (msg == WM_INITDIALOG) {
      self = reinterpret_cast<App*>(lp);
      SetWindowLongPtrW(hwnd, DWLP_USER, lp);
      self->hwnd_ = hwnd;
      remote_desktop::diagnostics::SetRole(kHost);
#ifdef REMOTE_DESKTOP_HOST
      self->host_view_.Init(hwnd);
#endif
      HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_LAUNCHER));
      SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
      SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
#ifndef REMOTE_DESKTOP_HOST
      LOGFONTW font{};
      HFONT original = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
      if (GetObjectW(original, sizeof(font), &font)) {
        font.lfHeight = MulDiv(font.lfHeight, 3, 2);
        font.lfWeight = FW_SEMIBOLD;
        std::ranges::copy(L"Segoe UI", font.lfFaceName);
        self->code_font_ = CreateFontIndirectW(&font);
        if (self->code_font_)
          SendDlgItemMessageW(hwnd, IDC_INVITATION, WM_SETFONT,
                              reinterpret_cast<WPARAM>(self->code_font_), TRUE);
      }

#else
      self->LayoutOptions();
      for (int id : {IDC_SEND_FILE, IDC_RESTART_ADMIN, IDC_SHARE_AUDIO})
        SetWindowSubclass(GetDlgItem(hwnd, id), LocalButton, id,
                          reinterpret_cast<DWORD_PTR>(self));
      self->elevated_ =
          base::GetCurrentProcessIntegrityLevel() == base::HIGH_INTEGRITY;
      if (self->elevated_) {
        SetDlgItemTextW(hwnd, IDC_RESTART_ADMIN, Wide(Id::kControlGranted));
        self->note_ = Id::kEndFullControl;
      }
#endif
      SendDlgItemMessageW(hwnd, IDC_INVITATION, EM_SETLIMITTEXT, 512, 0);
      if (!kHost)
        SendDlgItemMessageW(hwnd, IDC_INVITATION, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                            MAKELPARAM(6, 6));
      SetTimer(hwnd, 1, 120, nullptr);
      if (kHost)
        self->Start();
      else
        self->Text(self->launcher_.message());
      self->RefreshLabels();
      return TRUE;
    }
    if (!self)
      return FALSE;
#ifdef REMOTE_DESKTOP_HOST
    switch (msg) {
      case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        self->host_view_.Paint(dc);
        EndPaint(hwnd, &ps);
        return TRUE;
      }
      case WM_ERASEBKGND:
        // WM_PAINT fills the entire client area in the composited paint pass.
        SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, TRUE);
        return TRUE;
      case WM_PRINTCLIENT:
        self->host_view_.Paint(reinterpret_cast<HDC>(wp));
        return TRUE;
      case WM_DRAWITEM:
        return self->host_view_.DrawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLORBTN:
        return reinterpret_cast<INT_PTR>(self->host_view_.ControlColor(
            reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp)));
      case WM_NCHITTEST:
        if (self->host_view_.IsCaption({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
          SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, HTCAPTION);
          return TRUE;
        }
        break;
      case WM_DPICHANGED: {
        const auto* bounds = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, bounds->left, bounds->top, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
        self->host_view_.UpdateFonts(HIWORD(wp));
        self->LayoutOptions();
        return TRUE;
      }
      case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU && (!lp || lp == 's' || lp == 'S')) {
          self->host_view_.OpenSettings();
          return TRUE;
        }
        break;
    }
#endif
    if (msg == WM_CTLCOLORDLG)
      return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_WINDOW));
    if (msg == WM_CTLCOLORSTATIC) {
      HDC dc = reinterpret_cast<HDC>(wp);
      SetBkColor(dc, GetSysColor(COLOR_WINDOW));
      if (IsWindowEnabled(reinterpret_cast<HWND>(lp)))
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
      return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_WINDOW));
    }
    if (msg == WM_TIMER) {
      loc::RefreshLanguage();
      if (self->preference_ != loc::Preference() || self->language_ != loc::EffectiveLanguage())
        self->RefreshLabels();
      self->Poll();
      return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
      self->Close();
      return TRUE;
    }
    if (msg != WM_COMMAND)
      return FALSE;
    if (remote_desktop::support::HandleWinCommand(hwnd, LOWORD(wp)))
      return TRUE;
    switch (LOWORD(wp)) {
      case IDM_LANGUAGE_SYSTEM:
      case IDM_LANGUAGE_CHINESE:
      case IDM_LANGUAGE_ENGLISH:
        loc::SetLanguage(LOWORD(wp) == IDM_LANGUAGE_SYSTEM ? loc::Language::kSystem
                         : LOWORD(wp) == IDM_LANGUAGE_CHINESE ? loc::Language::kChinese
                                                              : loc::Language::kEnglish);
        self->RefreshLabels();
        break;
#ifdef REMOTE_DESKTOP_HOST
      case IDC_SETTINGS:
        self->host_view_.OpenSettings();
        break;
      case IDC_MINIMIZE:
        ShowWindow(hwnd, SW_MINIMIZE);
        break;
      case IDC_CLOSE_HOST:
        self->Close();
        break;
      case IDC_SHARE_AUDIO:
        if (HIWORD(wp) == BN_CLICKED && self->TakeLocalClick(IDC_SHARE_AUDIO, lp)) {
          const bool enable = IsDlgButtonChecked(hwnd, IDC_SHARE_AUDIO) != BST_CHECKED;
          const char command = enable ? remote_desktop::kEnableAudioCommand
                                      : remote_desktop::kDisableAudioCommand;
          DWORD written = 0;
          if (WriteFile(self->input_.get(), &command, 1, &written, nullptr) && written == 1)
            self->audio_pending_ = true;
          else
            self->Text(Id::kDisconnected);
          self->Buttons();
        }
        break;
      case IDC_OPTIONS:
        self->options_expanded_ = !self->options_expanded_;
        self->LayoutOptions();
        break;
      case IDC_SEND_FILE:
        if (HIWORD(wp) == BN_CLICKED && self->TakeLocalClick(IDC_SEND_FILE, lp)) {
          DWORD written;
          char command = self->host_.unread().has_value() ? remote_desktop::kOpenChatCommand
                                           : remote_desktop::kSendFileCommand;
          if (WriteFile(self->input_.get(), &command, 1, &written, nullptr) &&
              written == 1) {
            if (!self->host_.unread().has_value())
              self->file_ready_ = false;
            self->Buttons();
          } else {
            self->Text(Id::kDisconnectedFile);
          }
        }
        break;
      case IDC_RESTART_ADMIN:
        if (HIWORD(wp) == BN_CLICKED && self->TakeLocalClick(IDC_RESTART_ADMIN, lp))
          self->RestartAsAdmin();
        break;
#endif
      case IDC_INVITATION:
        if (HIWORD(wp) == EN_CHANGE) {
          if (!kHost && self->launcher_.input_enabled()) {
            self->launcher_.InputChanged(self->InvitationText());
            self->Text(self->launcher_.message());
          }
          self->Buttons();
        }
        break;
      case IDOK:
      case IDC_PRIMARY:
        if (!IsWindowEnabled(GetDlgItem(hwnd, IDC_PRIMARY)))
          break;
        if (kHost) {
          if (self->CopyCode())
            self->Text(Id::kCodeCopied);
        } else if (self->process_.IsValid()) {
          if (self->launcher_.Stop())
            self->BeginStop();
        } else {
          self->Start();
        }
        break;
      case IDC_TOGETHER:
      case IDC_RENEW:
        if (kHost && !self->host_.requested() && !self->host_.stopping()) {
          if (self->process_.IsValid()) {
            self->Stop(HostLauncher::AfterStop::kRenew);
          } else
            self->Start();
        }
        break;
      default:
        return FALSE;
    }
    return TRUE;
  }
  void Text(loc::Message message) {
    status_ = std::move(message);
    const auto text = kHost && status_.id == Id::kCodeExpires
                          ? std::string(loc::Tr(Id::kHostWaitingCode)) : status_.Render();
    SetDlgItemTextW(hwnd_, IDC_STATUS, base::UTF8ToWide(text).c_str());
  }
  bool CopyCode() {
    const std::wstring text = base::UTF8ToWide(host_.code());
    if (text.empty() || !OpenClipboard(hwnd_))
      return false;
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    bool copied = false;
    if (data) {
      auto* dest = static_cast<wchar_t*>(GlobalLock(data));
      if (dest) {
        std::copy_n(text.c_str(), text.size() + 1, dest);
        GlobalUnlock(data);
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
      }
      if (!copied)
        GlobalFree(data);
    }
    CloseClipboard();
    return copied;
  }
#ifdef REMOTE_DESKTOP_HOST
  void LabelOptions() {
    std::wstring label(options_expanded_ ? L"▾  " : L"▸  ");
    label += Wide(Id::kAssistanceOptions);
    SetDlgItemTextW(hwnd_, IDC_OPTIONS, label.c_str());
  }
  void LayoutOptions() {
    LabelOptions();
    host_view_.Layout(options_expanded_, note_ != Id::kElevationNote);
  }
  void SetNote(Id id) {
    note_ = id;
    SetDlgItemTextW(hwnd_, IDC_ADMIN_NOTE, Wide(note_));
    LayoutOptions();
  }
#endif
  void RefreshLabels() {
    language_ = loc::EffectiveLanguage();
    preference_ = loc::Preference();
#ifdef REMOTE_DESKTOP_HOST
    HMENU bar = host_view_.menu();
#else
    HMENU bar = GetMenu(hwnd_);
#endif
    HMENU settings = GetSubMenu(bar, 0);
    remote_desktop::support::AppendWinMenu(settings);
    remote_desktop::support::RefreshWinMenu(settings);
    HMENU languages = GetSubMenu(settings, 0);
    const auto rename = [](HMENU menu, UINT position, Id text) {
      MENUITEMINFOW info{sizeof(info)};
      info.fMask = MIIM_STRING;
      info.dwTypeData = const_cast<wchar_t*>(Wide(text));
      SetMenuItemInfoW(menu, position, TRUE, &info);
    };
    rename(bar, 0, Id::kAppMenu);
    rename(settings, 0, Id::kLanguage);
    rename(languages, 0, Id::kSystem);
    const UINT checked = preference_ == loc::Language::kSystem ? IDM_LANGUAGE_SYSTEM
                         : preference_ == loc::Language::kChinese ? IDM_LANGUAGE_CHINESE
                                                                  : IDM_LANGUAGE_ENGLISH;
    CheckMenuRadioItem(languages, IDM_LANGUAGE_SYSTEM, IDM_LANGUAGE_ENGLISH, checked, MF_BYCOMMAND);
    if (!kHost)
      DrawMenuBar(hwnd_);
    SetWindowTextW(hwnd_, base::UTF8ToWide(loc::WindowTitle(kHost ? Id::kHostTitle : Id::kViewerTitle)).c_str());
    SetDlgItemTextW(hwnd_, IDC_INTRO, Wide(kHost ? Id::kHostIntro : Id::kViewerIntro));
#ifdef REMOTE_DESKTOP_HOST
    host_view_.RefreshLabels();
    LayoutOptions();
    SetDlgItemTextW(hwnd_, IDC_PRIMARY, Wide(Id::kCopyCode));
    SetDlgItemTextW(hwnd_, IDC_RENEW, Wide(Id::kRenew));
    SetDlgItemTextW(hwnd_, IDC_SHARE_AUDIO, Wide(Id::kShareSystemAudio));
    SetDlgItemTextW(hwnd_, IDC_TOGETHER, Wide(Id::kTogether));
    SetDlgItemTextW(hwnd_, IDC_RESTART_ADMIN, Wide(elevated_ ? Id::kControlGranted : Id::kFullControl));
    SetDlgItemTextW(hwnd_, IDC_ADMIN_NOTE, Wide(note_));
    RefreshChat();
#endif
    Text(status_);
    Buttons();
  }
  void RefreshChat() {
    std::wstring title = host_.unread() ? base::UTF8ToWide(host_.ChatLabel())
                                        : Wide(file_ready_ ? Id::kSendFileToPeer : Id::kChat);
    SetDlgItemTextW(hwnd_, IDC_SEND_FILE, title.c_str());
  }
  void Close() {
    closing_ = true;
    if (process_.IsValid())
      Stop();
    else
      EndDialog(hwnd_, 0);
  }
#ifdef REMOTE_DESKTOP_HOST
  void RestartAsAdmin() {
    if (elevated_ || elevating_ || host_.stopping() || closing_)
      return;
    base::FilePath executable;
    if (!base::PathService::Get(base::FILE_EXE, &executable)) {
      SetNote(Id::kHostPathMissing);
      return;
    }
    base::CommandLine command(executable);
    const auto& source = *base::CommandLine::ForCurrentProcess();
    if (source.HasSwitch(kSignalingServerSwitch)) {
      command.CopySwitchesFrom(source, {kSignalingServerSwitch});
    } else if (source.HasSwitch(kSignalingConfigSwitch)) {
      auto profile = source.GetSwitchValuePath(kSignalingConfigSwitch);
      if (!profile.empty())
        profile = base::MakeAbsoluteFilePath(profile);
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
#endif
  void Buttons() {
    if (kHost) {
      EnableWindow(GetDlgItem(hwnd_, IDC_PRIMARY),
                   host_.copy_enabled());
#ifdef REMOTE_DESKTOP_HOST
      EnableWindow(GetDlgItem(hwnd_, IDC_SHARE_AUDIO),
                   audio_available_ && !audio_pending_ && host_.connected() &&
                       !host_.stopping() && !closing_);
      EnableWindow(GetDlgItem(hwnd_, IDC_SEND_FILE),
                   host_.connected() && (file_ready_ || host_.unread()) && !host_.stopping() &&
                       !closing_ && !elevating_);
      EnableWindow(GetDlgItem(hwnd_, IDC_RESTART_ADMIN),
                   !elevated_ && !elevating_ && !host_.stopping() && !closing_);
#endif
      EnableWindow(GetDlgItem(hwnd_, IDC_RENEW), !host_.requested() && !host_.stopping());
      EnableWindow(GetDlgItem(hwnd_, IDC_TOGETHER), !host_.requested() && !host_.stopping());
    } else {
      SetDlgItemTextW(hwnd_, IDC_PRIMARY, Wide(launcher_.button_label()));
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
    if (kHost)
      host_.LaunchFailed(attempt_, reason);
    else
      launcher_.LaunchFailed(attempt_, reason);
    Text(reason);
    Buttons();
  }
  void Start() {
    file_ready_ = false;
    pending_.clear();
    std::string invitation;
    if (kHost) {
      const auto started = host_.Start();
      if (!started)
        return;
      attempt_ = *started;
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
    Text(kHost ? loc::Message(host_.status()) : launcher_.message());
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
    command.CopySwitchesFrom(*base::CommandLine::ForCurrentProcess(),
                             {kSignalingServerSwitch, kSignalingConfigSwitch});
    if (!kHost) {
      command.CopySwitchesFrom(*base::CommandLine::ForCurrentProcess(),
                               {"render-log", "viewer-renderer", "viewer-video-codec"});
    }
    if (kHost && IsDlgButtonChecked(hwnd_, IDC_TOGETHER) == BST_CHECKED)
      command.AppendSwitch("simultaneous-input");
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
    deadline_ = base::TimeTicks::Now() +
                base::Seconds(kHost ? 60 : ViewerLauncher::kStartupTimeoutSeconds);
    if (!kHost) {
      invitation += '\n';
      DWORD n;
      if (!WriteFile(input_.get(), invitation.data(),
                     static_cast<DWORD>(invitation.size()), &n, nullptr) ||
          n != invitation.size())
        Stop();
    }
    Buttons();
  }
  bool Stopping() const { return kHost ? host_.stopping() : launcher_.stopping(); }
  void Stop(HostLauncher::AfterStop after = HostLauncher::AfterStop::kEnd) {
    if (kHost ? host_.Stop(after) : launcher_.Stop(ViewerLauncher::StopReason::kSessionError))
      BeginStop();
  }
  void BeginStop() {
    if (kHost)
      SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
    input_.Close();
    deadline_ = base::TimeTicks::Now() + base::Seconds(8);
    Text(kHost ? loc::Message(host_.status()) : launcher_.message());
    Buttons();
  }
  void Event(std::string_view line) {
    if (Stopping())
      return;
#ifdef REMOTE_DESKTOP_HOST
    if (line.starts_with("AUDIO_")) {
      if (line == "AUDIO_READY") {
        audio_available_ = true;
      } else if (line == "AUDIO_UNAVAILABLE") {
        audio_available_ = false;
        SetNote(Id::kAudioUnavailable);
      } else {
        audio_pending_ = false;
        CheckDlgButton(hwnd_, IDC_SHARE_AUDIO, line == "AUDIO_ON" ? BST_CHECKED : BST_UNCHECKED);
        if (line == "AUDIO_ERROR")
          SetNote(Id::kAudioFailed);
        else if (note_ == Id::kAudioFailed)
          SetNote(elevated_ ? Id::kEndFullControl : Id::kElevationNote);
      }
      Buttons();
      return;
    }
#endif
    if (line.starts_with("ICE_SELECTED ")) {
      auto path = base::CommandLine::ForCurrentProcess()->GetSwitchValuePath("route-log");
      if (!path.empty()) {
        base::File log(path, base::File::FLAG_OPEN_ALWAYS | base::File::FLAG_APPEND);
        log.WriteAtCurrentPosAndCheck(base::as_byte_span(std::string(line) + "\n"));
      }
      return;
    }
    if (!kHost && launcher_.OnLine(attempt_, line)) {
      deadline_ = {};
      if (launcher_.connected())
        SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
      Text(launcher_.message());
      Buttons();
      return;
    }
    if (kHost && host_.OnLine(attempt_, line)) {
      if (line.starts_with("CHAT_READY ") || line == "CHAT_OFF" || line == "DISCONNECTED") {
        if (line == "DISCONNECTED") {
          file_ready_ = false;
          deadline_ = {};
          SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
        }
      } else {
        if (host_.awaiting_claim(attempt_) && line.starts_with("READY ")) {
          SetDlgItemTextW(hwnd_, IDC_INVITATION, base::UTF8ToWide(remote_desktop::DisplaySupportCode(host_.code())).c_str());
          deadline_ = base::TimeTicks::Now() +
                      base::Seconds(remote_desktop::kSupportCodeLifetimeSeconds);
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
    } else if (line == "UPLOAD_SENT")
      Text(Id::kFileSent);
    else if (line == "UPLOAD_SAVED")
      Text(Id::kFileReceived);
    else if (line == "UPLOAD_CANCELED")
      Text(Id::kFileCanceled);
    else if (line == "UPLOAD_ERROR")
      Text(Id::kFileFailed);
    else if (line == "UPLOAD_DISCONNECTED")
      Text(Id::kFileDisconnected);
    Buttons();
  }
  void Poll() {
    if (!process_.IsValid())
      return;
    int code = 0;
    const bool exited = process_.WaitForExitWithTimeout(base::TimeDelta(), &code);
    DWORD bytes = 0;
    while (PeekNamedPipe(output_.get(), nullptr, 0, nullptr, &bytes, nullptr) &&
           bytes) {
      char data[2048];
      DWORD n;
      if (!ReadFile(output_.get(), data, std::min<DWORD>(bytes, sizeof(data)),
                    &n, nullptr) ||
          !n)
        break;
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
#ifdef REMOTE_DESKTOP_HOST
      audio_available_ = false;
      audio_pending_ = false;
      CheckDlgButton(hwnd_, IDC_SHARE_AUDIO, BST_UNCHECKED);
      if (note_ == Id::kAudioFailed || note_ == Id::kAudioUnavailable)
        SetNote(elevated_ ? Id::kEndFullControl : Id::kElevationNote);
#endif
      file_ready_ = false;
      input_.Close();
      output_.Close();
      job_.Close();
      if (closing_) {
        EndDialog(hwnd_, 0);
        return;
      }
      if (kHost && host_.requested())
        CheckDlgButton(hwnd_, IDC_TOGETHER, BST_UNCHECKED);
      const bool again = kHost && host_.Finished(attempt_, code == 0);
      const bool restore_focus = !kHost && launcher_.user_stopping();
      if (!kHost)
        launcher_.Finished(attempt_, code == 0);
      if (kHost)
        SetDlgItemTextW(hwnd_, IDC_INVITATION, L"");
      if (again)
        Start();
      else if (!kHost)
        Text(launcher_.message());
      else {
        Text(host_.status());
        RefreshChat();
      }
      Buttons();
      if (restore_focus && GetActiveWindow() == hwnd_)
        SetFocus(GetDlgItem(hwnd_, IDC_INVITATION));
      return;
    }
    if (!deadline_.is_null() && base::TimeTicks::Now() >= deadline_) {
      if (Stopping())
        job_.Close();
      else
        Stop(kHost && host_.awaiting_claim(attempt_) ? HostLauncher::AfterStop::kExpired
                                                     : HostLauncher::AfterStop::kSessionError);
    }
  }
  loc::Language preference_ = loc::Language::kSystem;
  loc::Language language_ = loc::Language::kSystem;
  loc::Message status_{Id::kPreparing};
#ifdef REMOTE_DESKTOP_HOST
  Id note_ = Id::kElevationNote;
#endif
  HostLauncher host_;
  HFONT code_font_ = nullptr;
  HWND hwnd_ = nullptr;
  Handle job_, input_, output_;
  base::Process process_;
  base::TimeTicks deadline_;
  bool file_ready_ = false;
  std::string pending_;
  ViewerLauncher launcher_;
  ViewerLauncher::Attempt attempt_ = 0;
#ifdef REMOTE_DESKTOP_HOST
  remote_desktop::HostLauncherView host_view_;
  bool audio_available_ = false;
  bool audio_pending_ = false;
  bool options_expanded_ = false;
  HWND local_button_ = nullptr;
  bool elevated_ = false;
  bool elevating_ = false;
#endif
  bool closing_ = false;
};
}  // namespace

int WINAPI wWinMain(HINSTANCE module, HINSTANCE, wchar_t*, int) {
  base::AtExitManager exit;
  base::CommandLine::Init(0, nullptr);
#ifdef WRD_WINDOWS_HARDWARE_ENCODING
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("desktop-session"))
    remote_desktop::InitializeWindowsDesktopRateControl();
#endif
  logging::LoggingSettings logging_settings;
  logging_settings.logging_dest = logging::LOG_NONE;
  logging::InitLogging(logging_settings);
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("version")) {
    base::RouteStdioToConsole(false);
    return remote_desktop::PrintProductVersion();
  }
  if (!base::CommandLine::ForCurrentProcess()->HasSwitch("desktop-session"))
    return static_cast<int>(App().Show(module));
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0 ||
      !remote_desktop::InitializeSessionIcu())
    return 2;
#ifdef REMOTE_DESKTOP_HOST
  int result = remote_desktop::RunHost();
#else
  int result = remote_desktop::RunViewer(ReadInvitation());
#endif
  WSACleanup();
  return result;
}
