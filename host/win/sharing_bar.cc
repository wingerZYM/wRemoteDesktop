#include "remote_desktop/host/win/sharing_bar.h"

#include <algorithm>
#include <commctrl.h>
#include "remote_desktop/host/manual_control.h"
#include "remoting/host/win/input_extra_info.h"  // nogncheck: shared input signature.

#include "base/win/scoped_gdi_object.h"
#include "base/win/scoped_hdc.h"
#include "base/win/scoped_select_object.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/host/win/sharing_resources.h"

namespace remote_desktop {
namespace {
// BN_CLICKED is sent synchronously. Message source is only reliable in the
// original button event, not when processing the parent WM_COMMAND.
LRESULT CALLBACK PauseButton(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                             UINT_PTR, DWORD_PTR) {
  if (msg == WM_LBUTTONUP ||
      ((msg == WM_KEYUP || msg == WM_KEYDOWN) &&
       (wp == VK_SPACE || wp == VK_RETURN))) {
    INPUT_MESSAGE_SOURCE source{};
    if (GetCurrentInputMessageSource(&source) &&
        source.originId == IMO_HARDWARE &&
        GetMessageExtraInfo() != remoting::kCrdInputExtraInfo) {
      SetPropW(hwnd, L"WRDLocalPause", reinterpret_cast<HANDLE>(1));
      LRESULT result = DefSubclassProc(hwnd, msg, wp, lp);
      RemovePropW(hwnd, L"WRDLocalPause");
      return result;
    }
  }
  return DefSubclassProc(hwnd, msg, wp, lp);
}
}  // namespace

bool HandlePauseCommand(HWND dialog, bool expanded, WPARAM command, LPARAM source) {
  HWND button = reinterpret_cast<HWND>(source);
  if (!expanded || LOWORD(command) != IDC_WRD_SHARING_PAUSE ||
      HIWORD(command) != BN_CLICKED || !button ||
      GetDlgItem(dialog, IDC_WRD_SHARING_PAUSE) != button ||
      !GetPropW(button, L"WRDLocalPause")) {
    return false;
  }
  ManualControl::Get().Toggle();
  return true;
}

bool LayoutSharingBar(HWND dialog, bool expanded, int work_width, int dpi) {
  using l10n::Id;
  using l10n::Wide;
  if (!work_width) {
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST),
                        &monitor)) {
      work_width = monitor.rcWork.right - monitor.rcWork.left;
    } else {
      work_width = GetSystemMetrics(SM_CXSCREEN);
    }
  }
  const auto px = [dpi](int n) { return MulDiv(n, dpi, 96); };
  HWND pause = GetDlgItem(dialog, IDC_WRD_SHARING_PAUSE);
  HWND stop = GetDlgItem(dialog, IDC_DISCONNECT);
  HWND more = GetDlgItem(dialog, IDC_WRD_SHARING_DETAILS);
  HWND heading = GetDlgItem(dialog, IDC_WRD_SHARING_HEADING);
  HWND detail = GetDlgItem(dialog, IDC_DISCONNECT_SHARINGWITH);
  HWND icon = GetDlgItem(dialog, IDC_WRD_SHARING_ICON);
  if (!pause || !stop || !more || !heading || !detail || !icon) {
    return false;
  }

  SetWindowTextW(dialog, Wide(Id::kSharingTitle));
  const bool paused = ManualControl::Get().paused();
  const auto heading_id = paused ? Id::kSharingPaused : Id::kSharingHeading;
  const auto action = paused ? Id::kResumeRemote : Id::kPauseRemote;
  SetWindowSubclass(pause, PauseButton, 1, 0);
  SetWindowTextW(pause, Wide(action));
  SetWindowTextW(heading, Wide(heading_id));
  SetWindowTextW(detail, Wide(Id::kSharingDetail));
  SetWindowTextW(more, Wide(expanded ? Id::kSharingLess : Id::kSharingMore));
  SetWindowTextW(stop, Wide(Id::kStopSharing));

  base::win::ScopedGetDC dc(heading);
  base::win::ScopedSelectObject font(
      dc, reinterpret_cast<HFONT>(SendMessageW(heading, WM_GETFONT, 0, 0)));
  auto measure = [&](Id label, int width = 0) {
    RECT rect{0, 0, width, 0};
    DrawTextW(
        dc, Wide(label), -1, &rect,
        DT_CALCRECT | DT_NOPREFIX | (width ? DT_WORDBREAK : DT_SINGLELINE));
    return SIZE{rect.right, rect.bottom};
  };
  int pad = px(8), gap = px(6), inset = px(6), image = px(18);
  int move = 0;
#ifdef IDC_TOGGLE_ALIGNMENT
  move = px(24) + gap;
#endif
  const SIZE title = measure(heading_id);
  const int button = std::max(px(28), static_cast<int>(title.cy) + px(8));
  const int stop_width = measure(Id::kStopSharing).cx + px(20);
  const int more_width =
      std::max(measure(Id::kSharingMore).cx, measure(Id::kSharingLess).cx) +
      px(14);
  const int controls = more_width + gap + stop_width;
  const int start = pad + move + image + gap;
  const int normal = start + title.cx + px(12) + controls + pad;
  const int width = std::min(normal, work_width);
  const bool stacked = normal > width;
  const int text_width = width - start - pad - (stacked ? 0 : controls + gap);
  if (text_width <= 0 || width < controls + 2 * pad) {
    return false;
  }
  const int text_height = measure(heading_id, text_width).cy;
  const int row = std::max(button, text_height);
  const int actions_y = inset + (stacked ? row + gap : (row - button) / 2);
  const int body_y = actions_y + button + gap;
  const int body_height = measure(Id::kSharingDetail, width - 2 * pad).cy;
  const int pause_y = body_y + body_height + gap;
  const int height = (expanded ? pause_y : actions_y) + button + inset;
  const int pause_width = std::min(width - 2 * pad,
                                   static_cast<int>(measure(action).cx) + px(20));

  auto place = [](HWND control, int x, int y, int w, int h) {
    return SetWindowPos(control, nullptr, x, y, w, h,
                        SWP_NOACTIVATE | SWP_NOZORDER);
  };
#ifdef IDC_TOGGLE_ALIGNMENT
  if (!place(GetDlgItem(dialog, IDC_TOGGLE_ALIGNMENT), pad,
             inset + (row - px(24)) / 2, px(24), px(24))) {
    return false;
  }
#endif
  if (!place(icon, pad + move, inset + (row - image) / 2, image, image) ||
      !place(heading, start, inset + (row - text_height) / 2, text_width,
             text_height) ||
      !place(more, width - pad - controls, actions_y, more_width, button) ||
      !place(stop, width - pad - stop_width, actions_y, stop_width, button) ||
      !place(pause, pad, pause_y, pause_width, button) ||
      !place(detail, pad, body_y, width - 2 * pad, body_height) ||
      !SetWindowPos(dialog, nullptr, 0, 0, width, height,
                    SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER)) {
    return false;
  }
  ShowWindow(pause, expanded ? SW_SHOWNA : SW_HIDE);
  ShowWindow(detail, expanded ? SW_SHOWNA : SW_HIDE);
  base::win::ScopedGDIObject<HRGN> region(
      CreateRoundRectRgn(0, 0, width + 1, height + 1, px(14), px(14)));
  if (!region.is_valid() || !SetWindowRgn(dialog, region.get(), TRUE)) {
    return false;
  }
  // SetWindowRgn takes ownership on success.
  (void)region.release();
  return true;
}
}  // namespace remote_desktop
