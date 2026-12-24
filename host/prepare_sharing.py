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
    source = ('#include "remote_desktop/app/l10n/language.h"\n'
              '#include "remote_desktop/host/win/sharing_bar.h"\n'
              '#include "remote_desktop/host/win/sharing_resources.h"\n'
              '#include "remote_desktop/shared/win/accent_button.h"\n' + source)
    source = replace_once(source, "  bool SetStrings();", """  bool expanded_ = false;
  remote_desktop::l10n::Language language_ {};
  bool SetStrings();""")
    # Preserve the native move control, hotkey, stop command and placement.
    # The indicator does not show a remote identity or use upstream text sizing.
    source = section(source, "  std::wstring button_text;", "\n}\n\n}  // namespace\n\n// static",
                     """  remote_desktop::l10n::RefreshLanguage();
  language_ = remote_desktop::l10n::EffectiveLanguage();
  return remote_desktop::LayoutSharingBar(hwnd_, expanded_, 0, GetDpiForWindow(hwnd_));""")
    source = replace_once(source, "  if (!SetStrings()) {",
                          "  SetTimer(hwnd_, 9101, 750, nullptr);\n  if (!SetStrings()) {")
    source = replace_once(source, "        case IDC_DISCONNECT:", """        case IDC_WRD_SHARING_PAUSE:
          if (remote_desktop::HandlePauseCommand(hwnd, expanded_, wparam, lparam)) {
            if (SetStrings()) SetDialogPosition();
          }
          return TRUE;
        case IDC_WRD_SHARING_DETAILS:
          if (HIWORD(wparam) == BN_CLICKED) {
            expanded_ = !expanded_;
            if (SetStrings()) SetDialogPosition();
          }
          return TRUE;
        case IDC_DISCONNECT:""")
    source = replace_once(source, "  switch (message) {", """  switch (message) {
    case WM_NOTIFY:
      return remote_desktop::DrawAccentButton(hwnd, lparam, IDC_DISCONNECT, true);
    case WM_DPICHANGED:
      // Let the dialog manager scale the fonts before measuring them again.
      PostMessageW(hwnd, WM_APP + 91, 0, 0);
      return FALSE;
    case WM_APP + 91:
      if (SetStrings()) SetDialogPosition();
      return TRUE;
    case WM_TIMER:
      if (wparam != 9101) return FALSE;
      remote_desktop::l10n::RefreshLanguage();
      if (language_ != remote_desktop::l10n::EffectiveLanguage() && SetStrings())
        SetDialogPosition();
      return TRUE;
""")
    source = replace_once(source, "    case WM_DISPLAYCHANGE:",
                          "    case WM_DISPLAYCHANGE:\n      SetStrings();")
    source = replace_once(source, "CreatePen(PS_SOLID, 5, RGB(0.13 * 255, 0.69 * 255, 0.11 * 255))",
                          "CreatePen(PS_SOLID, 3, RGB(12, 125, 109))")
elif upstream.suffix == ".cc":
    source = '#include "remote_desktop/host/linux/sharing_ui.h"\n' + source
    source = section(source, '  std::string message_text =', '  SetDialogPosition();\n  gtk_window_present(window);',
                     "")
    source = replace_once(source, 'kVerticalPadding = 8;', 'kVerticalPadding = 5;')
    source = replace_once(source, 'kHorizontalPadding = 12;', 'kHorizontalPadding = 8;')
    source = replace_once(source, 'kBorderWidth = 6.0;', 'kBorderWidth = 4.0;')
    # The first draw can precede configure-event, particularly without a
    # window manager. Paint the full allocation even on that first frame.
    source = replace_once(source, "DrawBackground(cr, current_width_, current_height_);",
                          "DrawBackground(cr, gtk_widget_get_allocated_width(widget),\n"
                          "                 gtk_widget_get_allocated_height(widget));")
    # Size and brand the controls before GTK realizes or maps the window.
    marker = "  // Override any theme setting for the text color"
    source = replace_once(source, marker,
                          "  remote_desktop::StyleSharingBar(window, GTK_BOX(button_row),\n"
                          "      GTK_LABEL(message_.get()), button_.get(), [this] { UpdateToggleButtonText(); });\n\n" + marker)
else:
    # ld64 -ObjC also loads the stock Objective-C classes from libcommon.
    # Give the adapted controller, view and window their own runtime names.
    source = replace_once(source, "[path setLineWidth:4]", "[path setLineWidth:2]")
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
    source = replace_once(source, 'NSRect screenRect = primaryScreen.frame;',
                          'NSRect screenRect = primaryScreen.visibleFrame;')
    source = replace_once(source, 'kTopMargin = 40.0;', 'kTopMargin = 4.0;')
    source = replace_once(source, 'kBottomMargin = 80.0;', 'kBottomMargin = 4.0;')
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
