"""Build Chromium X11 input with an optional clipboard reader."""
from pathlib import Path
import sys


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Review Chromium X11 input changes: " + old)
    return text.replace(old, new)


strategy, header, source, strategy_out, header_out, source_out = map(Path, sys.argv[1:])
strategy_out.parent.mkdir(exist_ok=True, parents=True)
strategy_out.write_text(
    '#include "remote_desktop/host/linux/x11_input.h"\n' +
    replace(strategy.read_text(),
            "InputInjector::Create(input_task_runner_, ui_task_runner_)",
            "remote_desktop::CreateX11Input(input_task_runner_, ui_task_runner_)"))

# platform_impls is a source_set on 138. Use a separate type so we never
# redefine the linked upstream injector. Its other input paths stay intact.
header_out.write_text(header.read_text()
                      .replace("REMOTING_HOST_LINUX_INPUT_INJECTOR_X11_H_",
                               "REMOTE_DESKTOP_HOST_LINUX_SESSION_INPUT_X11_H_")
                      .replace("InputInjectorX11", "SessionInputX11"))
text = replace(source.read_text(), '"remoting/host/linux/input_injector_x11.h"',
               '"remote_desktop/host/linux/session_input_x11.h"')
# Create() immediately subscribes to XFixes, before Start() sees the stub.
text = '#include "remote_desktop/app/settings/preferences.h"\n' + text
text = replace(text, "  clipboard_ = Clipboard::Create();",
               "  if (remote_desktop::prefs::Session().send_text())\n"
               "    clipboard_ = Clipboard::Create();")
for call in ("clipboard_->Start(std::move(client_clipboard));",
             "clipboard_->InjectClipboardEvent(event);"):
    text = replace(text, "  " + call, "  if (clipboard_)\n    " + call)
source_out.write_text(text.replace("InputInjectorX11", "SessionInputX11"))
