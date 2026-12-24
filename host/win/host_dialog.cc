#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/win/host_dialog.h"
#include "remote_desktop/host/consent_dialog.h"
#include "base/functional/callback_helpers.h"

#include <windows.h>
#include <commctrl.h>

#include <atomic>
#include <memory>
#include <string>

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "remote_desktop/host/win/sharing_resources.h"

#include "remote_desktop/app/l10n/language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Wide;

namespace remoting {
namespace {
using remote_desktop::ConsentStatus;
struct DialogState {
  std::atomic_bool canceled = false;
  bool timed_out = false;  // Only accessed on the native dialog thread.
  remote_desktop::ReportConsent report;
};
using Result = It2MeConfirmationDialog::Result;
constexpr auto kConsentTimeout = base::Minutes(1);

HRESULT CALLBACK OnDialogEvent(HWND window, UINT event, WPARAM elapsed, LPARAM,
                               LONG_PTR data) {
  auto& state = *reinterpret_cast<DialogState*>(data);
  if (event == TDN_CREATED) {
    const UINT dpi = GetDpiForWindow(window);
    auto icon = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_WRD_ASSIST),
                           IMAGE_ICON, GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                           GetSystemMetricsForDpi(SM_CYSMICON, dpi), LR_SHARED);
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(window);
    // Let TaskDialog focus nDefaultButton. Its visible buttons are nested
    // controls without direct child IDs, so GetDlgItem would clear focus.
    if (!state.canceled.load())
      state.report.Run(ConsentStatus::kWaiting);
  }
  if ((event == TDN_CREATED || event == TDN_TIMER) &&
      (state.canceled.load() || (event == TDN_TIMER &&
                           elapsed >= kConsentTimeout.InMilliseconds()))) {
    state.timed_out = !state.canceled.load();
    PostMessageW(window, TDM_CLICK_BUTTON, IDNO, 0);
  }
  return S_OK;
}

Result AskCustomer(std::shared_ptr<DialogState> state) {
  if (state->canceled.load())
    return Result::CANCEL;
  loc::ReloadLanguageForPrompt();
  const TASKDIALOG_BUTTON buttons[] = {{IDNO, Wide(Id::kCancel)}, {IDYES, Wide(Id::kAllow)}};
  TASKDIALOGCONFIG config{sizeof(config)};
  config.hInstance = GetModuleHandleW(nullptr);
  config.dwFlags = TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION;
  config.pszWindowTitle = Wide(Id::kRequestTitle);
  config.pszMainIcon = MAKEINTRESOURCEW(IDI_WRD_ASSIST);
  config.pszMainInstruction = Wide(Id::kRequestQuestion);
  std::wstring detail = std::wstring(Wide(Id::kConsentDetail)) + L"\n\n" +
                        Wide(Id::kConsentReminderNote) + L"\n" + Wide(Id::kPrefReminder);
  config.pszContent = detail.c_str();
  namespace prefs = remote_desktop::prefs;
  constexpr int kFirstInterval = 110;
  const TASKDIALOG_BUTTON intervals[] = {
      {kFirstInterval, Wide(Id::kPrefMinutes15)},
      {kFirstInterval + 1, Wide(Id::kPrefMinutes30)},
      {kFirstInterval + 2, Wide(Id::kPrefMinutes60)},
      {kFirstInterval + prefs::kUnlimitedReminder, Wide(Id::kPrefUnlimited)}};
  config.cRadioButtons = std::size(intervals);
  config.pRadioButtons = intervals;
  config.nDefaultRadioButton = kFirstInterval + prefs::Session()[prefs::kReminder];
  config.cxWidth = 242;
  config.pButtons = buttons;
  config.cButtons = std::size(buttons);
  config.nDefaultButton = IDNO;
  config.pfCallback = &OnDialogEvent;
  config.lpCallbackData = reinterpret_cast<LONG_PTR>(state.get());
  int button = IDNO;
  int interval = config.nDefaultRadioButton;
  HRESULT result = TaskDialogIndirect(&config, &button, &interval, nullptr);
  if (state->canceled.load())
    return Result::CANCEL;
  if (FAILED(result)) {
    state->report.Run(ConsentStatus::kDialogFailed);
    return Result::CANCEL;
  }
  if (!state->timed_out && button == IDYES) {
    if (!prefs::ApproveSharing(interval-kFirstInterval)) {
      state->report.Run(ConsentStatus::kDialogFailed);
      return Result::CANCEL;
    }
    state->report.Run(ConsentStatus::kAccepted);
    return Result::OK;
  }
  state->report.Run(state->timed_out ? ConsentStatus::kTimeout : ConsentStatus::kDeclined);
  return Result::CANCEL;
}

class HostDialog final : public remote_desktop::ConsentDialog {
 public:
  HostDialog(remote_desktop::ReportConsent report, remote_desktop::WaitForConsentReceipt wait) : ConsentDialog(std::move(wait)) { state_->report = std::move(report); }
  ~HostDialog() override { state_->canceled.store(true); }

  void Show(const std::string&, ResultCallback callback) override {
    // TaskDialogIndirect runs a native modal loop. Keep the Host UI sequence
    // available to process pipe closure and destruction of the session proxy.
    runner_->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&AskCustomer, state_),
        base::BindOnce(&HostDialog::OnResult, weak_.GetWeakPtr(), std::move(callback)));
  }

 private:
  void OnResult(ResultCallback callback, Result result) { ReturnResult(std::move(callback), result); }
  std::shared_ptr<DialogState> state_ = std::make_shared<DialogState>();
  scoped_refptr<base::SingleThreadTaskRunner> runner_ = base::ThreadPool::CreateCOMSTATaskRunner(
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
      base::SingleThreadTaskRunnerThreadMode::DEDICATED);
  base::WeakPtrFactory<HostDialog> weak_{this};
};
}  // namespace

std::unique_ptr<It2MeConfirmationDialog> HostConfirmationDialogFactory::Create() {
  return remote_desktop::CreateConsentDialog(base::DoNothing(), {});
}
}  // namespace remoting

std::unique_ptr<remoting::It2MeConfirmationDialog> remote_desktop::CreateConsentDialog(
    ReportConsent report, WaitForConsentReceipt wait) {
  return std::make_unique<remoting::HostDialog>(std::move(report), std::move(wait));
}
