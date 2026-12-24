"""Adapt the local prompt and its upstream timer in one translation unit."""
from pathlib import Path
import re
import sys


def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError("Review Chromium's continue-sharing prompt: " + old)
    return source.replace(old, new)


HEADER = '#include "remoting/host/continue_window.h"'


def prepare_controller(header, controller):
    # Keep the upstream activation delay, input handling and disconnect timer.
    # Both the first and repeated waits read the same approved session value.
    definition = header.read_text(encoding="utf-8").replace(
        "REMOTING_HOST_CONTINUE_WINDOW_H_", "WRD_HOST_CONTINUE_WINDOW_H_")
    body = replace(controller.read_text(encoding="utf-8"), HEADER, definition)
    body = replace(body, "constexpr base::TimeDelta kSessionExpirationTimeout = base::Minutes(30);",
                   "base::TimeDelta WRDReminderInterval() {\n"
                   "  return base::Minutes(remote_desktop::prefs::ApprovedMinutes());\n}")
    # A zero-delay timer would immediately pause the session. Skip scheduling
    # altogether for an explicitly approved unlimited session.
    start = """  session_expired_timer_.Start(FROM_HERE, kSessionExpirationTimeout, this,
                               &ContinueWindow::OnSessionExpired);"""
    if body.count(start) != 2:
        raise ValueError("Review both continue-sharing timer starts")
    return body.replace(start, """  const auto interval = WRDReminderInterval();
  if (interval.is_positive()) {
    session_expired_timer_.Start(FROM_HERE, interval, this,
                                 &ContinueWindow::OnSessionExpired);
  }""")


if sys.argv[1] == "--timer-test":
    header, controller, out = map(Path, sys.argv[2:])
    timer = prepare_controller(header, controller)
    feature = "#define WRD_DELAYED_CONFIRMATION 1\n" if "activation_delay_timer_" in timer else ""
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(feature + re.sub(r"\bContinueWindow\b", "WRDContinueWindow", timer),
                   encoding="utf-8")
    sys.exit(0)

src, header, controller, out = map(Path, sys.argv[1:])
text = src.read_text(encoding="utf-8")
text = replace(text, "HostWindow::CreateContinueWindow()", "CreateAssistContinueWindow()")
# Some upstream implementations also reside in libcommon. Keep C++ symbols
# and the macOS Objective-C class registration distinct from that copy.
text = re.sub(r"\b(ContinueWindow(?:Gtk|Win|Mac(?:Controller)?))\b", r"WRD\1", text)
ids = {"IDS_CONTINUE_PROMPT": "ContinueQuestion", "IDS_CONTINUE_BUTTON": "ContinueSharing",
       "IDS_STOP_SHARING_BUTTON": "StopSharing"}
if src.name == "continue_window_win.cc":
    button = "IDC_CONTINUE_DEFAULT" if "IDC_CONTINUE_DEFAULT" in text else "IDC_CONTINUE_BUTTON"
    text = replace(text, "  ShowWindow(hwnd_, SW_SHOW);", f"""
  wrd_ui::ReloadLanguageForPrompt();
  SetWindowTextW(hwnd_, wrd_ui::Wide(wrd_ui::Id::kContinueTitle));
  SetDlgItemTextW(hwnd_, IDC_CONTINUE_MESSAGE, wrd_ui::Wide(wrd_ui::Id::kContinueQuestion));
  SetDlgItemTextW(hwnd_, {button}, wrd_ui::Wide(wrd_ui::Id::kContinueSharing));
  SetDlgItemTextW(hwnd_, IDC_CONTINUE_CANCEL, wrd_ui::Wide(wrd_ui::Id::kStopSharing));
  SendMessageW(hwnd_, DM_SETDEFID, IDC_CONTINUE_CANCEL, 0);
  ShowWindow(hwnd_, SW_SHOW);
  if (IsWindowEnabled(GetDlgItem(hwnd_, IDC_CONTINUE_CANCEL)))
    SetFocus(GetDlgItem(hwnd_, IDC_CONTINUE_CANCEL));""")
elif src.suffix == ".mm":
    for upstream, key in ids.items():
        text = replace(text, f"l10n_util::GetNSString({upstream})", f"@(wrd_ui::Tr(wrd_ui::Id::k{key}))")
    text = replace(text, "  _continue_alert = [[NSAlert alloc] init];",
                   "  wrd_ui::ReloadLanguageForPrompt();\n  _continue_alert = [[NSAlert alloc] init];")
    after = "  NSWindow* continue_window = _continue_alert.window;"
    text = replace(text, after, after + '\n  continue_window.title = @(wrd_ui::Tr(wrd_ui::Id::kContinueTitle));')
    if "NSButton* cancel_button =" in text:
        text = replace(text, "  [_continue_alert layout];",
                       '  continue_button.keyEquivalent = @"";\n  [_continue_alert layout];\n'
                       '  _continue_alert.window.defaultButtonCell = cancel_button.cell;\n'
                       '  _continue_alert.window.initialFirstResponder = cancel_button;')
else:
    ids["IDS_PRODUCT_NAME"] = "ContinueTitle"
    for upstream, key in ids.items():
        text = replace(text, f"l10n_util::GetStringUTF8({upstream}).c_str()", f"wrd_ui::Tr(wrd_ui::Id::k{key})")
    at = "  continue_window_ = gtk_dialog_new_with_buttons("
    text = replace(text, at, "  wrd_ui::ReloadLanguageForPrompt();\n" + at)
    text, count = re.subn(r"(gtk_dialog_set_default_response\(GTK_DIALOG\(continue_window_\.get\(\)\),\s*)GTK_RESPONSE_(?:OK|CANCEL)",
                          r"\1GTK_RESPONSE_CANCEL", text)
    if count != 1:
        raise ValueError("Review the default response for the continue-sharing prompt")

includes = ('#include "remote_desktop/app/l10n/language.h"\n'
            '#include "remote_desktop/host/sharing_indicator.h"\n'
            'namespace wrd_ui = remote_desktop::l10n;\n')
text = re.sub(r"\bContinueWindow\b", "WRDContinueWindow", replace(text, HEADER, prepare_controller(header, controller)))
includes += '#include "remote_desktop/app/settings/preferences.h"\n'
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(includes + text, encoding="utf-8")
