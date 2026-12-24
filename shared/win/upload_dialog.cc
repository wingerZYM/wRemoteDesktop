#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/upload_dialog.h"

#include "remote_desktop/shared/conversation.h"

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <thread>

#include "base/task/bind_post_task.h"
#include "base/strings/utf_string_conversions.h"
#include "base/win/scoped_com_initializer.h"

using remote_desktop::l10n::Id;
namespace remote_desktop {
namespace {
using Microsoft::WRL::ComPtr;

// The picker runs a modal shell message loop on this dedicated STA. Its
// owner's timer can close it even if the peer cancels or the session ends.
class Dialog final : public UploadDialog {
 public:
  explicit Dialog(bool picker_only = false) : picker_only_(picker_only) {}
  ~Dialog() override {
    stop_ = true;
    if (thread_.joinable())
      thread_.join();
  }
  void Show(bool sender, std::string name, uint64_t size, Picked picked,
            base::OnceClosure cancel) override {
    sender_ = sender;
    name_ = base::UTF8ToWide(name);
    size_ = size;
    picked_ = base::BindPostTaskToCurrentDefault(std::move(picked));
    cancel_ = base::BindPostTaskToCurrentDefault(std::move(cancel));
    thread_ = std::thread(&Dialog::Run, this);
  }
  void Progress(uint64_t bytes, uint64_t size) override {
    size_ = size;
    bytes_ = bytes;
    approved_ = true;
  }
  void Saving() override { saving_ = true; }

 private:
  void Run() {
    base::win::ScopedCOMInitializer com;
    l10n::ReloadLanguageForPrompt();
    WNDCLASSW cls{};
    cls.lpfnWndProc = Proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"wRDFileUpload";
    cls.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&cls);
    HWND hwnd =
        CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName,
                        sender_ ? l10n::Wide(Id::kSendFileTitle)
                                : l10n::Wide(Id::kReceiveFileTitle),
                        WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
                        490, 165, nullptr, nullptr, cls.hInstance, this);
    if (!hwnd || !com.Succeeded()) {
      if (hwnd)
        DestroyWindow(hwnd);
      std::move(cancel_).Run();
      return;
    }
    if (!picker_only_) {
      ShowWindow(hwnd, SW_SHOWNORMAL);
      SetForegroundWindow(hwnd);
    }
    if (sender_ || picker_only_)
      PostMessageW(hwnd, WM_COMMAND, IDOK, 0);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      if (!IsDialogMessageW(hwnd, &msg)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    }
  }
  HWND Control(HWND owner, const wchar_t* type, const wchar_t* caption,
               int id, int x, int y, int width, int height) {
    HWND control = CreateWindowW(type, caption,
        WS_CHILD | WS_VISIBLE | (id ? WS_TABSTOP : SS_NOPREFIX),
        x, y, width, height, owner, reinterpret_cast<HMENU>(INT_PTR(id)),
        nullptr, nullptr);
    SendMessageW(control, WM_SETFONT,
                 reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return control;
  }
  static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<Dialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return self ? self->Handle(hwnd, msg, wp, lp)
                : DefWindowProcW(hwnd, msg, wp, lp);
  }
  void Choose(HWND hwnd) {
    l10n::ReloadLanguageForPrompt();
    const CLSID id = sender_ ? CLSID_FileOpenDialog : CLSID_FileSaveDialog;
    if (FAILED(CoCreateInstance(id, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&picker_)))) {
      Cancel(hwnd);
      return;
    }
    DWORD flags = 0;
    picker_->GetOptions(&flags);
    flags |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT;
    if (sender_) {
      picker_->SetTitle(l10n::Wide(Id::kChooseOutgoing));
      picker_->SetOkButtonLabel(l10n::Wide(Id::kSend));
    } else {
      flags &= ~FOS_OVERWRITEPROMPT;
      picker_->SetFileName(name_.c_str());
      picker_->SetTitle(l10n::Wide(Id::kReceiveNewName));
      picker_->SetOkButtonLabel(l10n::Wide(Id::kSaveIncoming));
    }
    picker_->SetOptions(flags);
    while (SUCCEEDED(picker_->Show(hwnd)) && !stop_) {
      ComPtr<IShellItem> item;
      PWSTR path = nullptr;
      if (FAILED(picker_->GetResult(&item)) ||
          FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        break;
      base::FilePath result(path);
      CoTaskMemFree(path);
      if (!sender_ && GetFileAttributesW(result.value().c_str()) != INVALID_FILE_ATTRIBUTES) {
        picker_->SetTitle(l10n::Wide(Id::kNameExists));
        continue;
      }
      picker_.Reset();
      SetWindowTextW(status_, sender_ ? l10n::Wide(Id::kAwaitSave)
                                      : l10n::Wide(Id::kPreparingReceive));
      ShowWindow(GetDlgItem(hwnd, IDOK), SW_HIDE);
      SetWindowTextW(GetDlgItem(hwnd, IDCANCEL),
                     l10n::Wide(Id::kCancelTransfer));
      std::move(picked_).Run(std::move(result));
      return;
    }
    picker_.Reset();
    Cancel(hwnd);
  }
  void Cancel(HWND hwnd) {
    if (!stop_ && cancel_)
      std::move(cancel_).Run();
    DestroyWindow(hwnd);
  }
  LRESULT Handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
      case WM_CREATE: {
        std::wstring title = sender_
                                 ? l10n::Wide(Id::kChooseOutgoing)
                                 : base::UTF8ToWide(l10n::IncomingFileLabel(
                                       base::WideToUTF8(name_), size_.load()));
        status_ = Control(hwnd, L"STATIC", title.c_str(), 0, 16, 14, 444, 48);
        Control(hwnd, L"BUTTON",
                sender_ ? l10n::Wide(Id::kChooseFile)
                        : l10n::Wide(Id::kPickDestination),
                IDOK, 162, 74, 146, 29);
        Control(hwnd, L"BUTTON",
                sender_ ? l10n::Wide(Id::kCancel) : l10n::Wide(Id::kReject),
                IDCANCEL, 320, 74, 130, 29);
        SetTimer(hwnd, 1, 100, nullptr);
        return 0;
      }
      case WM_TIMER:
        if (stop_) {
          if (picker_) {
            // Close() can report success without ending Show() during shell
            // initialization. Let the modal loop process a normal close once
            // its own window is visible. The timer retries until Show exits.
            HWND popup = GetWindow(hwnd, GW_ENABLEDPOPUP);
            if (popup && popup != hwnd && GetWindow(popup, GW_OWNER) == hwnd &&
                GetWindowThreadProcessId(popup, nullptr) ==
                    GetCurrentThreadId() &&
                IsWindowVisible(popup)) {
              PostMessageW(popup, WM_CLOSE, 0, 0);
            }
          } else {
            DestroyWindow(hwnd);
          }
        } else if (saving_) {
          SetWindowTextW(status_, l10n::Wide(sender_ ? Id::kWaitingForSave
                                                    : Id::kSavingFile));
          EnableWindow(GetDlgItem(hwnd, IDCANCEL), FALSE);
        } else if (approved_ && !picker_) {
          auto bytes = bytes_.load();
          auto size = size_.load();
          const int percent = Percent(bytes, size);
          std::wstring label =
              std::wstring(l10n::Wide(sender_ ? Id::kSendProgress
                                              : Id::kReceiveProgress)) +
              std::to_wstring(percent) + L"%\n" +
              base::UTF8ToWide(l10n::Message{
                  l10n::ByteCountUnit(size),
                  std::to_string(bytes) + " / " + std::to_string(size)}
                                   .Render());
          if (label != last_label_) {
            SetWindowTextW(status_, label.c_str());
            last_label_ = std::move(label);
          }
        }
        return 0;
      case WM_COMMAND:
        if (LOWORD(wp) == IDOK && picked_ && !picker_ && !stop_)
          Choose(hwnd);
        else if (LOWORD(wp) == IDCANCEL && !picker_)
          Cancel(hwnd);
        return 0;
      case WM_CLOSE:
        if (!picker_)
          Cancel(hwnd);
        return 0;
      case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  std::atomic_bool stop_{false}, approved_{false}, saving_{false};
  std::atomic_uint64_t bytes_{0}, size_{0};
  const bool picker_only_;
  bool sender_ = false;
  std::wstring name_, last_label_;
  HWND status_ = nullptr;
  ComPtr<IFileDialog> picker_;
  Picked picked_;
  base::OnceClosure cancel_;
  std::thread thread_;
};
}  // namespace

std::unique_ptr<UploadDialog> MakeUploadDialog() {
  if (Conversation::Get().online())
    return MakeConversationDialog(
        base::BindRepeating([]() -> std::unique_ptr<UploadDialog> {
          return std::make_unique<Dialog>(true);
        }));
  return std::make_unique<Dialog>();
}
}  // namespace remote_desktop
