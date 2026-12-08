"""Keep the upstream indicator's session controls and replace its visible contents."""

from pathlib import Path
import re
import sys


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError("Review upstream sharing indicator: " + old)
    return source.replace(old, new)


def section(source, start, end, replacement):
    if source.count(start) != 1 or source.count(end) != 1:
        raise ValueError("Review upstream sharing indicator: " + start)
    a = source.index(start)
    b = source.index(end, a)
    return source[:a] + replacement + source[b:]


upstream, *headers, output = map(Path, sys.argv[1:])
source = upstream.read_text(encoding="utf-8")
if upstream.name == "disconnect_window_win.cc":
    source = '#include "remote_desktop/app/l10n/language.h"\n#include "remote_desktop/host/win/sharing_resources.h"\n#include "remote_desktop/shared/win/accent_button.h"\n' + source
    source = replace_once(source, "  bool SetStrings();",
                          "  remote_desktop::l10n::Language language_ {};\n  bool SetStrings();")
    source = replace_once(source, "  std::wstring button_text;", """
  using namespace remote_desktop::l10n;
  RefreshLanguage();
  language_ = EffectiveLanguage();
  SetWindowTextW(hwnd_, Wide(Id::kSharingTitle));
  SetDlgItemTextW(hwnd_, IDC_WRD_SHARING_HEADING, Wide(Id::kSharingHeading));
  SetWindowTextW(hwnd_button, Wide(Id::kStopSharing));
  SetWindowTextW(hwnd_message, Wide(Id::kSharingDetail));
  std::wstring button_text;""")
    source = replace_once(source, "  if (!SetStrings()) {",
                          "  SetTimer(hwnd_, 9101, 750, nullptr);\n  if (!SetStrings()) {")
    source = replace_once(source, "  switch (message) {", """  switch (message) {
    case WM_NOTIFY:
      return remote_desktop::DrawAccentButton(hwnd, lparam, IDC_DISCONNECT, true);
    case WM_TIMER:
      if (wparam != 9101) return FALSE;
      remote_desktop::l10n::RefreshLanguage();
      if (language_ != remote_desktop::l10n::EffectiveLanguage() && SetStrings())
        SetDialogPosition();
      return TRUE;
""")
    # Chromium lays out the detail line and move button. Leave room for
    # the heading as well.
    marker = "  button_rect.right = button_rect.left + control_width + margin * 2;"
    source = replace_once(source, marker, """  HWND heading = GetDlgItem(hwnd_, IDC_WRD_SHARING_HEADING);
  RECT heading_rect;
  LONG heading_width;
  if (!heading || !GetControlRect(heading, &heading_rect) ||
      !GetControlTextWidth(heading, Wide(Id::kSharingHeading), /*is_rtl=*/false,
                           &heading_width) ||
      !SetWindowPos(heading, nullptr, heading_rect.left, heading_rect.top,
                    heading_width, heading_rect.bottom - heading_rect.top,
                    SWP_NOZORDER)) {
    return false;
  }
  button_rect.left = std::max(button_rect.left,
                              heading_rect.left + heading_width + margin);
""" + marker)
    source = "#include <algorithm>\n" + source
elif upstream.suffix == ".cc":
    source = '#include "remote_desktop/host/linux/sharing_ui.h"\n' + source
    source = section(source, '  std::string message_text =', '  SetDialogPosition();\n  gtk_window_present(window);',
                     "")
    # Size and brand the controls before GTK realizes or maps the window.
    marker = "  // Override any theme setting for the text color"
    source = replace_once(source, marker,
                          "  remote_desktop::StyleSharingBar(window, GTK_BOX(button_row),\n"
                          "      GTK_LABEL(message_.get()), button_.get(), [this] { UpdateToggleButtonText(); });\n\n" + marker)
else:
    # ld64 -ObjC also loads the stock Objective-C classes from libcommon.
    # Give the adapted controller, view and window their own runtime names.
    header, = headers
    source = replace_once(source, '#import "remoting/host/disconnect_window_mac.h"',
                            header.read_text(encoding="utf-8"))
    source = re.sub(r"\b(DisconnectWindow(?:Controller|Mac)?|DisconnectView)\b",
                    r"WRD\1", source)
    source = '#import "remote_desktop/host/mac/sharing_ui.h"\n' + source
    source = replace_once(source, 'constexpr int kMaximumConnectedNameWidthInPixels = 600;\n', "")
    source = section(source, "  self.connectedToField =\n", '  [self setDialogPosition];\n}\n\n- (void)setDialogPosition',
                     "  self.disconnectButton = [NSButton buttonWithTitle:@\"停止共享\"\n"
                     "      target:self action:@selector(stopSharing:)];\n"
                     "  __weak __typeof__(self) weakSelf = self;\n"
                     "  WRDLayoutSharingBar(self.window, self.disconnectButton, self.toggleButton, ^{ [weakSelf updateToggleButtonText]; if (weakSelf.window.visible) [weakSelf setDialogPosition]; });\n\n")
# The upstream move button uses Chromium's resource locale. Use the language
# of the other wRD controls, including its screen-reader description.
source = '#include "remote_desktop/app/l10n/language.h"\n' + source
if upstream.name == "disconnect_window_win.cc":
    source = section(source, "  int string_id = (current_anchor()", "  if (hwnd_tooltip_) {\n    TOOLINFO tool_info",
                     "  std::wstring tooltip_text = remote_desktop::l10n::Wide(current_anchor() == WindowAnchor::kBottom ? "
                     "remote_desktop::l10n::Id::kMoveTop : remote_desktop::l10n::Id::kMoveBottom);\n")
elif upstream.suffix == ".mm":
    source = replace_once(source, "l10n_util::GetNSString(string_id)",
                          "@(remote_desktop::l10n::Tr(string_id == IDS_MOVE_TO_TOP_BUTTON ? "
                          "remote_desktop::l10n::Id::kMoveTop : remote_desktop::l10n::Id::kMoveBottom))")
else:
    source = replace_once(source, "l10n_util::GetStringUTF8(string_id)",
                          "remote_desktop::l10n::Tr(string_id == IDS_MOVE_TO_TOP_BUTTON ? "
                          "remote_desktop::l10n::Id::kMoveTop : remote_desktop::l10n::Id::kMoveBottom)")
source = '#include "remote_desktop/host/sharing_indicator.h"\n' + source
source = replace_once(source, "HostWindow::CreateDisconnectWindow()", "CreateAssistSharingIndicator()")
# The assistance session always uses the persistent indicator.
auto_hide = "std::unique_ptr<HostWindow> HostWindow::CreateAutoHidingDisconnectWindow("
if auto_hide in source:
    start = source.index(auto_hide)
    end = source.index("\n}", start) + len("\n}")
    source = source[:start] + source[end:]
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(source, encoding="utf-8")
