#include "remote_desktop/shared/win/resource_ids.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/win/conversation_panel.h"

#include <commctrl.h>
#include <shlobj.h>
#include <windowsx.h>
#include <algorithm>
#include <vector>
#include "base/auto_reset.h"
#include "base/win/window_enumerator.h"
#include "remote_desktop/shared/conversation_style.h"
#include "remoting/host/win/input_extra_info.h"  // nogncheck: shared input signature.
#include "base/strings/utf_string_conversions.h"
#include "base/strings/string_util.h"

using remote_desktop::l10n::Id;
namespace remote_desktop {
ConversationPanel::ConversationPanel() = default;
ConversationPanel::Row::Row() = default;
ConversationPanel::Row::~Row() = default;

namespace {
constexpr int kText = 2310, kHistory = 2311, kSend = 2312, kFile = 2313,
              kAccept = 2314, kCancel = 2315, kReveal = 2316;

bool ShowInFolder(const base::FilePath& path) {
  PIDLIST_ABSOLUTE item = nullptr;
  if (FAILED(SHParseDisplayName(path.value().c_str(), nullptr, &item, 0, nullptr)))
    return false;
  const HRESULT result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
  CoTaskMemFree(item);
  return SUCCEEDED(result);
}
COLORREF Color(uint32_t rgb) {
  return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
}

bool HardwareInput() {
  INPUT_MESSAGE_SOURCE source{};
  return GetCurrentInputMessageSource(&source) &&
         source.originId == IMO_HARDWARE &&
         GetMessageExtraInfo() != remoting::kCrdInputExtraInfo;
}
}  // namespace
ConversationPanel::~ConversationPanel() {
  Editing(false);
  if (hwnd_)
    DestroyWindow(hwnd_);
  DeleteObject(font_);
  DeleteObject(caption_font_);
}
bool ConversationPanel::Create(HWND owner, base::RepeatingClosure send_file) {
  host_ = !owner;
  owner_ = owner;
  send_file_ = std::move(send_file);
  WNDCLASSW wc{};
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_WRD_APP));
  wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
  wc.lpfnWndProc = Proc;
  wc.lpszClassName = L"wRDConversation";
  if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    return false;
  return CreateWindowExW(0, wc.lpszClassName, l10n::Wide(Id::kChat),
                         WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                         CW_USEDEFAULT, 480, 520, owner, nullptr, wc.hInstance,
                         this) != nullptr;
}

void ConversationPanel::Hide() {
  ShowWindow(hwnd_, SW_HIDE);
  Editing(false);
  if (owner_)
    SetForegroundWindow(owner_);
}

void ConversationPanel::Toggle() {
  if (!hwnd_) {
    return;
  }
  if (visible() && GetForegroundWindow() == hwnd_ && !IsIconic(hwnd_)) {
    Hide();
    return;
  }
  Reveal(true);
}

void ConversationPanel::Reveal(bool activate) {
  if (!visible() || IsIconic(hwnd_)) {
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
  }
  constexpr UINT flags =
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
  SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0, flags);
  if (!activate) {
    // With another process in the foreground, HWND_TOP can leave us behind
    // it. Return to the front of the normal band without taking focus.
    HWND above = GetWindow(hwnd_, GW_HWNDPREV);
    if (above && !(GetWindowLongW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
        !(GetWindowLongW(hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, flags)) {
      SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
    }
    return;
  }
  if (SetForegroundWindow(hwnd_) && GetForegroundWindow() == hwnd_) {
    SetFocus(edit_);
    seen_ = view_.notices;
  }
}

namespace {
int Scale(HWND h, int value) {
  return MulDiv(value, GetDpiForWindow(h), 96);
}
bool HighContrast() {
  HIGHCONTRASTW contrast{sizeof(contrast)};
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast,
                               0) &&
         (contrast.dwFlags & HCF_HIGHCONTRASTON);
}
COLORREF BubbleColor(bool outgoing) {
  if (HighContrast())
    return GetSysColor(COLOR_WINDOW);
  const bool dark = GetGValue(GetSysColor(COLOR_WINDOW)) < 128;
  return Color(BubbleColors(outgoing, dark).background);
}
}  // namespace

void ConversationPanel::RenderHistory(const Conversation::View& next) {
  SyncConversationRows(
      view_, next,
      [&](uint64_t key) {
        auto& row = rows_.at(key);
        DestroyWindow(row.body);
        if (row.accept)
          DestroyWindow(row.accept);
        if (row.cancel)
          DestroyWindow(row.cancel);
        rows_.erase(key);
      },
      [&](const auto& entry, bool added, bool day, bool accept, bool cancel) {
        auto& row = rows_[entry.sequence];
        if (added) {
          row.outgoing = entry.outgoing();
          row.body = CreateWindowExW(
              0, L"EDIT", L"",
              WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY, 0, 0, 1, 1,
              history_, nullptr, GetModuleHandleW(nullptr), nullptr);
          SetWindowSubclass(
              row.body,
              +[](HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR,
                  DWORD_PTR) -> LRESULT {
                if (msg == WM_MOUSEWHEEL)
                  return SendMessageW(GetParent(h), msg, wp, lp);
                return DefSubclassProc(h, msg, wp, lp);
              },
              1, 0);
          SendMessageW(row.body, WM_SETFONT, reinterpret_cast<WPARAM>(font_),
                       FALSE);
          SendMessageW(row.body, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                       0);
          if (entry.kind == Conversation::Kind::kFile) {
            row.file_id = entry.id;
          }
        }
        // Each button belongs to this transfer and is destroyed when its action
        // expires.
        auto button = [&](HWND& h, bool show, int id, const wchar_t* title) {
          if (h && GetDlgCtrlID(h) != id) {
            DestroyWindow(h);
            h = nullptr;
          }
          if (!show) {
            if (h)
              DestroyWindow(h);
            h = nullptr;
            return;
          }
          if (!h) {
            h = CreateWindowExW(0, L"BUTTON", title,
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 1, 1,
                                history_, reinterpret_cast<HMENU>(INT_PTR(id)),
                                GetModuleHandleW(nullptr), nullptr);
            SetWindowSubclass(h, ControlProc, 1,
                              reinterpret_cast<DWORD_PTR>(this));
            SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
          } else {
            SetWindowTextW(h, title);
          }
        };
        button(row.accept, accept || entry.can_reveal,
               entry.can_reveal ? kReveal : kAccept,
               l10n::Wide(entry.can_reveal ? Id::kShowInFolder
                                           : Id::kPickDestination));
        button(
            row.cancel, cancel, kCancel,
            accept ? l10n::Wide(Id::kReject) : l10n::Wide(Id::kCancelTransfer));
        std::string text = entry.Body();
        base::ReplaceSubstringsAfterOffset(&text, 0, "\r\n", "\n");
        base::ReplaceSubstringsAfterOffset(&text, 0, "\n", "\r\n");
        auto wide = base::UTF8ToWide(text);
        if (row.text != wide) {
          row.text = std::move(wide);
          row.natural_width = row.wrap_width = -1;
          SetWindowTextW(row.body, row.text.c_str());
        }
        row.phase = entry.file_phase;
        row.progress_percent = entry.progress_percent;
        row.day =
            day ? base::UTF8ToWide(next.DateLabel(entry)) : std::wstring();
        row.metadata = base::UTF8ToWide(entry.Caption());
      });
  std::wstring transcript;
  for (const auto& [key, row] : rows_)
    transcript += row.text + L"\r\n" + row.metadata + L"\r\n";
  SetWindowTextW(history_, transcript.c_str());
  LayoutHistory();
}

void ConversationPanel::LayoutHistory() {
  if (!history_)
    return;
  RECT bounds{};
  GetClientRect(history_, &bounds);
  int width = bounds.right;
  if (!width)
    return;
  const int pad = Scale(hwnd_, 10);
  const int action_gap = Scale(hwnd_, 6);
  int y = pad;
  HDC dc = GetDC(history_);
  auto old = SelectObject(dc, font_);
  TEXTMETRICW metric{};
  GetTextMetricsW(dc, &metric);
  auto action_width = [&](HWND button, int minimum_dip) {
    if (!button)
      return 0;
    RECT text{};
    const auto caption = base::win::GetWindowTextString(button);
    DrawTextW(dc, caption.c_str(), -1, &text,
              DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    return std::max<int>(Scale(hwnd_, minimum_dip), text.right + 2 * pad);
  };
  for (auto& [key, row] : rows_) {
    row.date = {0, y, width, y};
    if (!row.day.empty()) {
      row.date.bottom += metric.tmHeight + pad;
      y = row.date.bottom;
    }
    if (row.natural_width < 0) {
      RECT natural{};
      DrawTextW(dc, row.text.c_str(), -1, &natural,
                DT_CALCRECT | DT_NOPREFIX | DT_EXPANDTABS);
      row.natural_width = natural.right;
    }
    row.accept_width = action_width(row.accept, 112);
    row.cancel_width = action_width(row.cancel, row.accept ? 72 : 116);
    const bool both = row.accept && row.cancel;
    int actions = row.accept_width + row.cancel_width + (both ? action_gap : 0);
    row.stack_actions = both && actions + 4 * pad > width;
    if (row.stack_actions)
      actions = std::max(row.accept_width, row.cancel_width);
    const int action_rows = row.stack_actions ? 2 : (actions ? 1 : 0);
    const int icon_width = row.file_id ? Scale(hwnd_, 27) : 0;
    // Text normally wraps at 78% of the history. A file card can use the
    // remaining space to keep its actions readable.
    int w = std::max(std::min(row.natural_width + 3 + icon_width + 2 * pad,
                              width * 78 / 100),
                     actions + 2 * pad);
    w = std::clamp(w, 2 * pad + 1, std::max(width - 2 * pad, 2 * pad + 1));
    int x = row.outgoing ? width - pad - w : pad;
    // The native edit control measures wrapped lines, including an unbroken
    // filename or a full-length multi-line message, using its actual font.
    if (row.wrap_width != w - 2 * pad - icon_width) {
      row.wrap_width = std::max(1, w - 2 * pad - icon_width);
      SetWindowPos(row.body, nullptr, 0, 0, row.wrap_width, metric.tmHeight + 2,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
      int lines =
          static_cast<int>(SendMessageW(row.body, EM_GETLINECOUNT, 0, 0));
      row.body_height = std::max(1, lines) * metric.tmHeight + 2;
    }
    row.bubble = {
        x, y, x + w,
        y + row.body_height + 2 * pad + action_rows * Scale(hwnd_, 32) +
            (row.phase == Conversation::FilePhase::kTransferring ? Scale(hwnd_, 10) : 0)};
    row.caption = {pad, row.bubble.bottom + 2, width - pad,
                   row.bubble.bottom + metric.tmHeight + 4};
    y = row.caption.bottom + pad;
  }
  SelectObject(dc, old);
  ReleaseDC(history_, dc);
  bool follow = scroll_y_ >= max_scroll_ - 2;
  SCROLLINFO si{sizeof(si), SIF_PAGE | SIF_RANGE | SIF_DISABLENOSCROLL};
  si.nPage = bounds.bottom;
  si.nMax = std::max(0, y - 1);
  max_scroll_ = std::max<int>(0, y - bounds.bottom);
  SetScrollInfo(history_, SB_VERT, &si, TRUE);
  ScrollTo(follow ? max_scroll_ : scroll_y_);
}

void ConversationPanel::ScrollTo(int position) {
  scroll_y_ = std::clamp(position, 0, max_scroll_);
  SetScrollPos(history_, SB_VERT, scroll_y_, TRUE);
  PositionRows();
  InvalidateHistory();
}

void ConversationPanel::InvalidateHistory() {
  // WS_CLIPCHILDREN keeps the bubbles and their read-only edits in separate
  // paint regions. Repaint both after the final positions are known.
  RedrawWindow(history_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void ConversationPanel::PositionRows() {
  const int pad = Scale(hwnd_, 10);
  for (auto& [key, row] : rows_) {
    RECT r = row.bubble;
    OffsetRect(&r, 0, -scroll_y_);
    const int icon_width = row.file_id ? Scale(hwnd_, 27) : 0;
    MoveWindow(row.body, r.left + pad + icon_width, r.top + pad, row.wrap_width,
               row.body_height, FALSE);
    if (!row.accept && !row.cancel)
      continue;
    auto centered_x = [&](int width) {
      return r.left + (r.right - r.left - width) / 2;
    };
    const int gap = row.accept && row.cancel ? Scale(hwnd_, 6) : 0;
    const int group_width = row.accept_width + gap + row.cancel_width;
    int x = centered_x(row.stack_actions ? row.accept_width : group_width);
    int y = r.top + pad + row.body_height + Scale(hwnd_, 6);
    if (row.phase == Conversation::FilePhase::kTransferring)
      y += Scale(hwnd_, 10);
    if (row.accept) {
      MoveWindow(row.accept, x, y, row.accept_width, Scale(hwnd_, 26), FALSE);
      if (row.stack_actions) {
        x = centered_x(row.cancel_width);
        y += Scale(hwnd_, 32);
      } else {
        x += row.accept_width + gap;
      }
    }
    if (row.cancel)
      MoveWindow(row.cancel, x, y, row.cancel_width,
                 Scale(hwnd_, 26), FALSE);
  }
}

void ConversationPanel::PaintHistory(HDC dc, const RECT& dirty) {
  const int saved = SaveDC(dc);
  FillRect(dc, &dirty, GetSysColorBrush(COLOR_BTNFACE));
  OffsetViewportOrgEx(dc, 0, -scroll_y_, nullptr);
  SetBkMode(dc, TRANSPARENT);
  SelectObject(dc, caption_font_);
  const bool contrast = HighContrast();
  SetTextColor(dc, GetSysColor(contrast ? COLOR_WINDOWTEXT : COLOR_BTNTEXT));
  SelectObject(dc, GetStockObject(DC_PEN));
  SelectObject(dc, GetStockObject(DC_BRUSH));
  for (const auto& [key, row] : rows_) {
    if (row.caption.bottom < dirty.top + scroll_y_ ||
        row.date.top > dirty.bottom + scroll_y_)
      continue;
    if (!row.day.empty()) {
      RECT r = row.date;
      DrawTextW(dc, row.day.c_str(), -1, &r, DT_CENTER | DT_NOPREFIX);
    }
    SetDCBrushColor(dc, BubbleColor(row.outgoing));
    COLORREF border = GetSysColor(COLOR_3DSHADOW);
    if (!contrast && row.file_id &&
        row.phase == Conversation::FilePhase::kSaved)
      border = RGB(67, 132, 102);
    if (!contrast && row.file_id &&
        row.phase == Conversation::FilePhase::kFailed)
      border = RGB(174, 85, 85);
    SetDCPenColor(dc, border);
    auto r = row.bubble;
    int radius = Scale(hwnd_, 16);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    if (row.file_id) {
      const int x = r.left + Scale(hwnd_, 10);
      const int y = r.top + Scale(hwnd_, 10);
      const int w = Scale(hwnd_, 15), h = Scale(hwnd_, 20),
                fold = Scale(hwnd_, 5);
      POINT outline[] = {{x, y},         {x + w - fold, y}, {x + w, y + fold},
                         {x + w, y + h}, {x, y + h},        {x, y}};
      POINT corner[] = {
          {x + w - fold, y}, {x + w - fold, y + fold}, {x + w, y + fold}};
      SetDCPenColor(
          dc, contrast ? GetSysColor(COLOR_WINDOWTEXT) : RGB(36, 121, 111));
      Polyline(dc, outline, 6);
      Polyline(dc, corner, 3);
      if (row.phase == Conversation::FilePhase::kTransferring) {
        RECT track{r.left + Scale(hwnd_, 10), y + row.body_height + Scale(hwnd_, 3),
                   r.right - Scale(hwnd_, 10), y + row.body_height + Scale(hwnd_, 7)};
        FillRect(dc, &track, GetSysColorBrush(COLOR_3DSHADOW));
        track.right = track.left + MulDiv(track.right - track.left, row.progress_percent, 100);
        FillRect(dc, &track, GetSysColorBrush(COLOR_HIGHLIGHT));
      }
    }
    r = row.caption;
    DrawTextW(dc, row.metadata.c_str(), -1, &r,
              DT_NOPREFIX | (row.outgoing ? DT_RIGHT : DT_LEFT));
  }
  RestoreDC(dc, saved);
}

LRESULT CALLBACK ConversationPanel::HistoryProc(HWND h,
                                                UINT msg,
                                                WPARAM wp,
                                                LPARAM lp) {
  auto* self = reinterpret_cast<ConversationPanel*>(
      GetWindowLongPtrW(GetParent(h), GWLP_USERDATA));
  if (!self)
    return DefWindowProcW(h, msg, wp, lp);
  switch (msg) {
    case WM_SIZE:
      self->LayoutHistory();
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      HDC dc = BeginPaint(h, &ps);
      self->PaintHistory(dc, ps.rcPaint);
      EndPaint(h, &ps);
      return 0;
    }
    case WM_PRINTCLIENT: {
      // Themed buttons request their parent's background for rounded edges.
      // Paint the bubbles here too, never the plain text transcript.
      RECT bounds{};
      GetClientRect(h, &bounds);
      self->PaintHistory(reinterpret_cast<HDC>(wp), bounds);
      return 0;
    }
    case WM_MOUSEWHEEL:
      self->ScrollTo(self->scroll_y_ - MulDiv(GET_WHEEL_DELTA_WPARAM(wp),
                                              Scale(h, 48), WHEEL_DELTA));
      return 0;
    case WM_VSCROLL: {
      SCROLLINFO si{sizeof(si), SIF_ALL};
      GetScrollInfo(h, SB_VERT, &si);
      int next = self->scroll_y_;
      switch (LOWORD(wp)) {
        case SB_LINEUP:
          next -= Scale(h, 18);
          break;
        case SB_LINEDOWN:
          next += Scale(h, 18);
          break;
        case SB_PAGEUP:
          next -= si.nPage;
          break;
        case SB_PAGEDOWN:
          next += si.nPage;
          break;
        case SB_TOP:
          next = 0;
          break;
        case SB_BOTTOM:
          next = self->max_scroll_;
          break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:
          next = si.nTrackPos;
          break;
        default:
          return 0;
      }
      self->ScrollTo(next);
      return 0;
    }
    case WM_CTLCOLORSTATIC:
      for (const auto& [key, row] : self->rows_) {
        if (row.body != reinterpret_cast<HWND>(lp))
          continue;
        auto dc = reinterpret_cast<HDC>(wp);
        auto color = BubbleColor(row.outgoing);
        SetBkColor(dc, color);
        const bool dark = GetGValue(GetSysColor(COLOR_WINDOW)) < 128;
        SetTextColor(dc, HighContrast() ? GetSysColor(COLOR_WINDOWTEXT)
                                       : Color(BubbleColors(row.outgoing, dark).foreground));
        SetDCBrushColor(dc, color);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
      }
      break;
    case WM_COMMAND:
      if (HIWORD(wp) == BN_CLICKED && lp && (!self->host_ || self->physical_)) {
        auto ctrl = reinterpret_cast<HWND>(lp);
        for (const auto& [key, row] : self->rows_) {
          if (ctrl == row.accept || ctrl == row.cancel) {
            if (GetDlgCtrlID(ctrl) == kReveal) {
              if (self->physical_)
                Conversation::Get().RevealFile(row.file_id, ShowInFolder);
            } else {
              Conversation::Get().FileAction(row.file_id, ctrl == row.accept);
            }
            return 0;
          }
        }
      }
      break;
  }
  return DefWindowProcW(h, msg, wp, lp);
}
void ConversationPanel::Editing(bool focused) {
  if (host_ && editing_ != focused) {
    editing_ = focused;
    Conversation::Get().SetEditing(focused);
  }
}
void ConversationPanel::Refresh(bool can_send_file) {
  if (!hwnd_)
    return;
  Conversation::View next;
  if (Conversation::Get().Read(view_.revision, &next, view_.language)) {
    if (view_.language != next.language) {
      SetWindowTextW(hwnd_, l10n::Wide(Id::kChat));
      SetDlgItemTextW(hwnd_, kFile, l10n::Wide(Id::kSendFile));
      SetDlgItemTextW(hwnd_, kSend, l10n::Wide(Id::kSend));
    }
    const bool reveal =
        next.reveals > view_.reveals &&
        (!visible() || IsIconic(hwnd_) || GetForegroundWindow() != hwnd_);
    RenderHistory(next);
    view_ = std::move(next);
    if (reveal) {
      Reveal(false);
      ScrollTo(max_scroll_);
    }
    EnableWindow(edit_, view_.online);
    EnableWindow(GetDlgItem(hwnd_, kSend), view_.online);
  }
  // A dismissed prompt can activate a window on a background UI thread.
  // Pause immediately on WM_ACTIVATE, then reconcile with the actual foreground.
  // Keep the pause during a transient loss of foreground on the active thread.
  const HWND foreground = GetForegroundWindow();
  const bool shown = visible() && !IsIconic(hwnd_);
  const bool active = shown && foreground == hwnd_;
  if (host_ && (foreground || !shown || GetActiveWindow() != hwnd_))
    Editing(active);
  if (active)
    seen_ = view_.notices;
  EnableWindow(GetDlgItem(hwnd_, kFile), can_send_file && !view_.file_id);
}
void ConversationPanel::Send() {
  if (host_ && !physical_)
    return;
  std::vector<wchar_t> buf(GetWindowTextLengthW(edit_) + 1);
  GetWindowTextW(edit_, buf.data(), static_cast<int>(buf.size()));
  std::string text = base::WideToUTF8(buf.data());
  base::ReplaceSubstringsAfterOffset(&text, 0, "\r\n", "\n");
  if (Conversation::Get().Send(std::move(text)))
    SetWindowTextW(edit_, L"");
  else
    MessageBeep(MB_ICONINFORMATION);
}
LRESULT CALLBACK ConversationPanel::ControlProc(HWND h,
                                                UINT msg,
                                                WPARAM wp,
                                                LPARAM lp,
                                                UINT_PTR,
                                                DWORD_PTR data) {
  auto* p = reinterpret_cast<ConversationPanel*>(data);
  if (h == p->edit_) {
    if (msg == WM_IME_STARTCOMPOSITION)
      p->composing_ = true;
    if (msg == WM_IME_ENDCOMPOSITION || msg == WM_KILLFOCUS)
      p->composing_ = false;
    if (msg == WM_KEYDOWN && wp == VK_RETURN && !p->composing_ &&
        !(GetKeyState(VK_SHIFT) & 0x8000)) {
      base::AutoReset<bool> local(&p->physical_, HardwareInput());
      if (!(lp & (1L << 30)))
        p->Send();
      return 0;
    }
    if (msg == WM_CHAR && wp == '\r' && !p->composing_ &&
        !(GetKeyState(VK_SHIFT) & 0x8000))
      return 0;
  }
  if (msg == WM_LBUTTONUP || ((msg == WM_KEYUP || msg == WM_KEYDOWN) &&
                              (wp == VK_SPACE || wp == VK_RETURN))) {
    base::AutoReset<bool> local(&p->physical_, HardwareInput());
    if (h != p->edit_ && wp == VK_RETURN && msg == WM_KEYUP) {
      SendMessageW(h, BM_CLICK, 0, 0);
      return 0;
    }
    return DefSubclassProc(h, msg, wp, lp);
  }
  return DefSubclassProc(h, msg, wp, lp);
}
void ConversationPanel::UpdateFonts(UINT dpi) {
  NONCLIENTMETRICSW metrics{sizeof(metrics)};
  if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                                  &metrics, 0, dpi)) {
    return;
  }
  HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
  metrics.lfMessageFont.lfHeight = MulDiv(metrics.lfMessageFont.lfHeight, 9, 10);
  HFONT caption = CreateFontIndirectW(&metrics.lfMessageFont);
  if (!font || !caption) {
    DeleteObject(font);
    DeleteObject(caption);
    return;
  }
  EnumChildWindows(hwnd_, [](HWND child, LPARAM f) -> BOOL {
    SendMessageW(child, WM_SETFONT, f, FALSE);
    return TRUE;
  }, reinterpret_cast<LPARAM>(font));
  DeleteObject(font_);
  DeleteObject(caption_font_);
  font_ = font;
  caption_font_ = caption;
  for (auto& [key, row] : rows_)
    row.natural_width = row.wrap_width = -1;
}

bool ConversationPanel::Controls() {
  auto add = [&](const wchar_t* cls, const wchar_t* caption, DWORD style,
                 int id) {
    HWND child = CreateWindowExW(
        0, cls, caption, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 1, 1,
        hwnd_, reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr),
        nullptr);
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    SetWindowSubclass(child, ControlProc, 1, reinterpret_cast<DWORD_PTR>(this));
    return child;
  };
  // STATIC treats the background and its scrollbar as transparent to the
  // mouse. A window with native hit testing also supports thumb tracking.
  WNDCLASSW history_class{};
  history_class.hInstance = GetModuleHandleW(nullptr);
  history_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
  history_class.lpfnWndProc = HistoryProc;
  history_class.lpszClassName = L"wRDConversationHistory";
  if (!RegisterClassW(&history_class) &&
      GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return false;
  }
  history_ = CreateWindowExW(
      0, history_class.lpszClassName, L"",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_CLIPCHILDREN, 0, 0, 1, 1, hwnd_,
      reinterpret_cast<HMENU>(INT_PTR(kHistory)), history_class.hInstance,
      nullptr);
  if (!history_)
    return false;
  edit_ = add(L"EDIT", L"",
              WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, kText);
  SendMessageW(edit_, EM_SETLIMITTEXT, kMaxChatBytes, 0);
  add(L"BUTTON", l10n::Wide(Id::kSend), 0, kSend);
  add(L"BUTTON", l10n::Wide(Id::kSendFile), 0, kFile);
  return edit_ != nullptr;
}
LRESULT CALLBACK ConversationPanel::Proc(HWND h,
                                         UINT msg,
                                         WPARAM wp,
                                         LPARAM lp) {
  if (msg == WM_NCCREATE) {
    auto* p = static_cast<ConversationPanel*>(
        reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    p->hwnd_ = h;
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
  }
  auto* p =
      reinterpret_cast<ConversationPanel*>(GetWindowLongPtrW(h, GWLP_USERDATA));
  return p ? p->Handle(msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
}
LRESULT ConversationPanel::Handle(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_DPICHANGED: {
      UpdateFonts(HIWORD(wp));
      const auto& bounds = *reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd_, nullptr, bounds.left, bounds.top,
                   bounds.right - bounds.left, bounds.bottom - bounds.top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      LayoutHistory();
      return 0;
    }
    case WM_CREATE:
      UpdateFonts(GetDpiForWindow(hwnd_));
      return Controls() ? 0 : -1;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
      LayoutHistory();
      break;
    case WM_GETMINMAXINFO: {
      const UINT dpi = GetDpiForWindow(hwnd_);
      auto* limits = reinterpret_cast<MINMAXINFO*>(lp);
      limits->ptMinTrackSize = {MulDiv(320, dpi, 96), MulDiv(240, dpi, 96)};
      return 0;
    }
    case WM_CLOSE:
      Hide();
      return 0;
    case WM_NCDESTROY: {
      HWND h = hwnd_;
      hwnd_ = nullptr;
      return DefWindowProcW(h, msg, wp, lp);
    }
    case WM_ACTIVATE:
      Editing(LOWORD(wp) != WA_INACTIVE);
      if (LOWORD(wp) != WA_INACTIVE && history_) {
        InvalidateHistory();
      }
      break;
    case WM_SIZE: {
      const int pad = Scale(hwnd_, 8);
      const int w = std::max(1, int(LOWORD(lp)) - 2 * pad);
      const int h = std::max(1, int(HIWORD(lp)) - Scale(hwnd_, 96));
      MoveWindow(history_, 0, 0, int(LOWORD(lp)), h, TRUE);
      MoveWindow(edit_, pad, h + pad, w, Scale(hwnd_, 36), TRUE);
      const int bottom = h + Scale(hwnd_, 52);
      MoveWindow(GetDlgItem(hwnd_, kFile), pad, bottom, Scale(hwnd_, 104),
                 Scale(hwnd_, 30), TRUE);
      MoveWindow(GetDlgItem(hwnd_, kSend), pad + w - Scale(hwnd_, 72), bottom,
                 Scale(hwnd_, 72), Scale(hwnd_, 30), TRUE);
      return 0;
    }
    case WM_COMMAND:
      if (HIWORD(wp) != BN_CLICKED || !lp || (host_ && !physical_))
        break;
      switch (LOWORD(wp)) {
        case kSend:
          Send();
          break;
        case kFile:
          send_file_.Run();
          break;
      }
      return 0;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}
}  // namespace remote_desktop
