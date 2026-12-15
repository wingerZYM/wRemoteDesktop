#include "remote_desktop/app/win/launcher_view.h"

#include <commctrl.h>

#include <algorithm>
#include <utility>

#include "remote_desktop/app/win/app_ids.h"

namespace remote_desktop {
namespace {
using l10n::Id;
using l10n::Wide;

HFONT Font(int height,
           int weight,
           const wchar_t* face = L"Microsoft YaHei UI") {
  return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                     CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

UINT FitDpi(UINT dpi, const RECT& work, int width, int height) {
  const int x = MulDiv(work.right - work.left, USER_DEFAULT_SCREEN_DPI, width);
  const int y = MulDiv(work.bottom - work.top, USER_DEFAULT_SCREEN_DPI, height);
  return std::min({static_cast<int>(dpi), x, y});
}

}  // namespace

int LauncherView::Px(int dips) const {
  return MulDiv(dips, dpi_, USER_DEFAULT_SCREEN_DPI);
}

void LauncherView::Init(HWND window, bool host, const RECT* previous) {
  window_ = window;
  is_host_ = host;
  page_ = host ? Page::kCode : Page::kHome;
  menu_ = LoadMenuW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDR_APP_MENU));
  SetWindowLongPtrW(window_, GWL_EXSTYLE,
                    GetWindowLongPtrW(window_, GWL_EXSTYLE) | WS_EX_COMPOSITED);
  SetWindowLongPtrW(window_, GWL_STYLE,
                    GetWindowLongPtrW(window_, GWL_STYLE) & ~WS_CAPTION);
  // The layout below owns both the dialog and its child controls.
  SetDialogDpiChangeBehavior(window_, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
  const auto monitor =
      previous ? MonitorFromRect(previous, MONITOR_DEFAULTTONEAREST)
               : MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{sizeof(info)};
  GetMonitorInfoW(monitor, &info);
  const RECT work = info.rcWork;
  dpi_ = FitDpi(GetDpiForWindow(window_), work, kWidth, kHeight + 100);
  const int x =
      previous ? previous->left : (work.left + work.right - Px(kWidth)) / 2;
  const int y =
      previous ? previous->top : (work.top + work.bottom - Px(kHeight)) / 2;
  SetWindowPos(window_, nullptr, x, y, Px(kWidth), Px(kHeight),
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  UpdateFonts();
  if (host) {
    tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                               WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0,
                               0, window_, nullptr, nullptr, nullptr);
    TOOLINFOW tip{sizeof(tip)};
    tip.hwnd = window_;
    tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tip.uId =
        reinterpret_cast<UINT_PTR>(GetDlgItem(window_, IDC_RESTART_ADMIN));
    tip.lpszText = const_cast<wchar_t*>(Wide(Id::kElevationNote));
    SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, Px(310));
    SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
  }
  RefreshLabels();
}

void LauncherView::ChangeDpi(UINT dpi, const RECT& bounds) {
  MONITORINFO info{sizeof(info)};
  GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &info);
  dpi_ = FitDpi(dpi, info.rcWork, kWidth, kHeight + 100);
  SetWindowPos(window_, nullptr, bounds.left, bounds.top, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
  UpdateFonts();
  Layout();
}

void LauncherView::UpdateFonts() {
  brand_.reset(Font(Px(19), FW_BOLD, L"Segoe UI"));
  heading_.reset(Font(Px(22), FW_BOLD));
  title_.reset(Font(Px(26), FW_BOLD));
  body_.reset(Font(Px(14), FW_NORMAL));
  label_.reset(Font(Px(14), FW_SEMIBOLD));
  small_.reset(Font(Px(12), FW_NORMAL));
  hint_.reset(Font(Px(13), FW_NORMAL));
  digits_.reset(Font(Px(39), FW_BOLD, L"Consolas"));
  auto apply = [&](int id, HFONT font) {
    SendDlgItemMessageW(window_, id, WM_SETFONT, reinterpret_cast<WPARAM>(font),
                        FALSE);
  };
  apply(IDC_SESSION_TITLE, title_.get());
  apply(IDC_ROLE_LABEL, hint_.get());
  apply(IDC_PRIVACY, small_.get());
  apply(IDC_LOCAL_STATE, small_.get());
  apply(IDC_INVITATION, is_host_ ? digits_.get() : body_.get());
  SendDlgItemMessageW(window_, IDC_INVITATION, EM_SETMARGINS,
                      EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
  apply(IDC_EXPIRY, hint_.get());
  if (is_host_) {
    for (int id : {IDC_INTRO, IDC_TOGETHER, IDC_SHARE_AUDIO, IDC_ADMIN_NOTE}) {
      apply(id, body_.get());
    }
  } else {
    apply(IDC_HOST_TITLE, heading_.get());
    apply(IDC_VIEWER_TITLE, heading_.get());
    apply(IDC_HOST_DETAIL, body_.get());
    apply(IDC_VIEWER_DETAIL, body_.get());
    apply(IDC_CODE_HINT, hint_.get());
  }
}

void LauncherView::RefreshLabels() {
  SetDlgItemTextW(window_, IDC_SETTINGS, Wide(Id::kAppMenu));
  SetDlgItemTextW(window_, IDC_MINIMIZE, Wide(Id::kMinimizeWindow));
  SetDlgItemTextW(window_, IDC_CLOSE_HOST, Wide(Id::kCloseWindow));
  SetDlgItemTextW(window_, IDC_CONNECTION_INFO, Wide(Id::kConnectionInfo));
  SetDlgItemTextW(window_, IDC_ROLE_LABEL,
                  Wide(is_host_ ? Id::kGetHelp : Id::kGiveHelp));
  if (is_host_) {
    TOOLINFOW tip{sizeof(tip)};
    tip.hwnd = window_;
    tip.uFlags = TTF_IDISHWND;
    tip.uId =
        reinterpret_cast<UINT_PTR>(GetDlgItem(window_, IDC_RESTART_ADMIN));
    tip.lpszText = const_cast<wchar_t*>(Wide(Id::kElevationNote));
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0,
                 reinterpret_cast<LPARAM>(&tip));
    SetDlgItemTextW(window_, IDC_INTRO, Wide(Id::kReviewRequest));
    SetDlgItemTextW(window_, IDC_RENEW, Wide(Id::kReplaceCode));
  } else {
    constexpr std::pair<int, Id> labels[] = {
        {IDC_SHOW_DESKTOP, Id::kShowDesktop},
        {IDC_VIEWER_CHAT, Id::kChat},
        {IDC_HOST_TITLE, Id::kGetHelp},
        {IDC_VIEWER_TITLE, Id::kGiveHelp},
        {IDC_HOST_DETAIL, Id::kGetHelpDetail},
        {IDC_VIEWER_DETAIL, Id::kGiveHelpDetail},
        {IDC_GENERATE, Id::kGenerateCode},
        {IDC_CODE_HINT, Id::kSingleUseHint}};
    for (const auto& [id, label] : labels) {
      SetDlgItemTextW(window_, id, Wide(label));
    }
    SendDlgItemMessageW(window_, IDC_INVITATION, EM_SETCUEBANNER, TRUE,
                        reinterpret_cast<LPARAM>(Wide(Id::kInvitationHint)));
  }
  RefreshState();
  Layout();
}

void LauncherView::RefreshState() {
  Id state = Id::kLocalNotShared;
  Id title = Id::kEmpty;
  Id privacy = Id::kHomePrivacy;
  switch (page_) {
    case Page::kHome:
      break;
    case Page::kCode:
      title = Id::kGivePeerCode;
      if (status_ == Id::kCodeExpires) {
        state = Id::kWaitingForPeer;
      }
      break;
    case Page::kRequest:
      state = status_ == Id::kLocalApproved ? Id::kConnectingPeer
                                            : Id::kWaitingLocally;
      title = status_ == Id::kLocalApproved ? Id::kConnectingPeer
                                            : Id::kShareRequested;
      break;
    case Page::kSharing:
      state = Id::kSharingNow;
      title = Id::kSharingThisComputer;
      privacy = Id::kSharingPrivacy;
      break;
    case Page::kConnecting:
      privacy = Id::kHelpingPrivacy;
      state = Id::kConnectingPeer;
      title = Id::kGiveHelp;
      if (status_ == Id::kAwaitingConsent) {
        state = Id::kRequestSent;
        title = Id::kWaitForApproval;
      } else if (status_ == Id::kAwaitingFrame) {
        state = Id::kHelpingNow;
        title = Id::kWaitingForScreen;
      } else if (status_ == Id::kConsentAccepted) {
        title = Id::kConnectingPeer;
      }
      break;
    case Page::kHelping:
      state = Id::kHelpingNow;
      title = Id::kRemoteActive;
      privacy = Id::kHelpingPrivacy;
      break;
  }
  SetDlgItemTextW(window_, IDC_LOCAL_STATE, Wide(state));
  PositionState();
  SetDlgItemTextW(window_, IDC_SESSION_TITLE, Wide(title));
  SetDlgItemTextW(window_, IDC_PRIVACY, Wide(privacy));
}

void LauncherView::PositionState() {
  wchar_t caption[128]{};
  const int length =
      GetDlgItemTextW(window_, IDC_LOCAL_STATE, caption, ARRAYSIZE(caption));
  HDC dc = GetDC(window_);
  HGDIOBJ previous = SelectObject(dc, small_.get());
  SIZE size{};
  GetTextExtentPoint32W(dc, caption, length, &size);
  SelectObject(dc, previous);
  ReleaseDC(window_, dc);
  state_left_ = 667 - MulDiv(size.cx, USER_DEFAULT_SCREEN_DPI, dpi_);
  Place(IDC_LOCAL_STATE, state_left_, 15, 672 - state_left_, 28);
}

void LauncherView::Update(Page page, Id status, bool expanded, bool show_note) {
  if (page == page_ && status == status_ && expanded_ == expanded &&
      show_note_ == show_note) {
    return;
  }
  const bool notice = ShowNotice();
  const bool changed_page = page_ != page;
  const bool relayout =
      changed_page || expanded_ != expanded || show_note_ != show_note ||
      (status_ == Id::kCodeExpires) != (status == Id::kCodeExpires) ||
      (status_ == Id::kInvalidTwelveDigits) !=
          (status == Id::kInvalidTwelveDigits);
  page_ = page;
  status_ = status;
  expanded_ = expanded;
  show_note_ = show_note;
  RefreshState();
  if (relayout || notice != ShowNotice()) {
    Layout();
  } else {
    InvalidateRect(window_, nullptr, FALSE);
  }
  if (changed_page && GetActiveWindow() == window_) {
    const int action = is_host_              ? IDC_ROLE_BACK
                       : page == Page::kHome ? IDC_INVITATION
                                             : IDC_PRIMARY;
    SetFocus(GetDlgItem(window_, action));
  }
}

bool LauncherView::ShowNotice() const {
  return page_ == Page::kHome && status_ != Id::kEmpty &&
         status_ != Id::kInvalidTwelveDigits &&
         status_ != Id::kReadyToConnect && status_ != Id::kEnterHostCode;
}

int LauncherView::Height() const {
  if (expanded_) {
    return kHeight + (show_note_ ? 100 : 54);
  }
  return kHeight + (ShowNotice() ? 52 : 0);
}

void LauncherView::Place(int id, int x, int y, int w, int h, bool visible) {
  SetWindowPos(GetDlgItem(window_, id), nullptr, Px(x), Px(y),
               Px(x + w) - Px(x), Px(y + h) - Px(y),
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW |
                   (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
}

void LauncherView::LayoutHome() {
  const int offset = Height() - kHeight;
  Place(IDC_HOST_TITLE, 47, 209 + offset, 322, 33);
  Place(IDC_VIEWER_TITLE, 431, 209 + offset, 322, 33);
  Place(IDC_HOST_DETAIL, 47, 246 + offset, 322, 40);
  const bool error = status_ == Id::kInvalidTwelveDigits && !input_focused_;
  Place(IDC_VIEWER_DETAIL, 431, 246 + offset, 322, 40, !error);
  Place(IDC_CODE_HINT, 71, 290 + offset, 298, 42);
  Place(IDC_GENERATE, 47, 342 + offset, 322, 40);
  Place(IDC_INVITATION, 443, 301 + offset, 298, 22);
  Place(IDC_PRIMARY, 431, 342 + offset, 322, 40);
  if (error) {
    Place(IDC_STATUS, 431, 246, 322, 42);
  } else {
    Place(IDC_STATUS, 40, 86, 712, 33, ShowNotice());
  }
}

void LauncherView::LayoutHost() {
  const bool code = page_ == Page::kCode;
  const bool sharing = page_ == Page::kSharing;
  const bool pending = page_ == Page::kRequest;
  Place(IDC_INTRO, 50, 178, 700, 25, code);
  Place(IDC_INVITATION, 70, 236, 486, 50, code);
  Place(IDC_PRIMARY, 591, 239, 137, 40, code);
  Place(IDC_RENEW, 503, 317, 106, 32, code);
  // Match the 14-DIP inset of the chat button on the other side.
  const int back_x = sharing ? 750 - 14 - 130 : (pending ? 50 : 619);
  Place(IDC_ROLE_BACK, back_x,
        pending   ? 287
        : sharing ? 249
                  : 317,
        pending ? 150 : 130, code ? 32 : 40);
  Place(IDC_SEND_FILE, 64, 249, 180, 40, sharing);
  Place(IDC_TOGETHER, 51, 397, 249, 34, expanded_);
  Place(IDC_SHARE_AUDIO, sharing ? 266 : 306, sharing ? 252 : 397,
        sharing ? 325 : 247, 34, sharing || expanded_);
  Place(IDC_OPTIONS, 50, 360, 210, 33);
  Place(IDC_RESTART_ADMIN, 554, 396, 194, 34, expanded_);
  Place(IDC_ADMIN_NOTE, 51, 441, 696, 50, expanded_ && show_note_);
  if (code) {
    const bool waiting = status_ == Id::kCodeExpires;
    const int status_width =
        l10n::EffectiveLanguage() == l10n::Language::kEnglish ? 166 : 87;
    Place(IDC_STATUS, 65, waiting ? 323 : 312, waiting ? status_width : 423,
          waiting ? 23 : 47);
    Place(IDC_EXPIRY, 65 + status_width, 317, 215, 30, waiting);
  } else {
    Place(IDC_STATUS, 50, pending ? 236 : 181, 685, 46);
    Place(IDC_EXPIRY, 553, 102, 196, 27, sharing);
  }
}

void LauncherView::LayoutViewer() {
  for (int id : {IDC_HOST_TITLE, IDC_HOST_DETAIL, IDC_CODE_HINT, IDC_GENERATE,
                 IDC_VIEWER_TITLE, IDC_VIEWER_DETAIL, IDC_INVITATION}) {
    ShowWindow(GetDlgItem(window_, id), SW_HIDE);
  }
  if (page_ == Page::kHelping) {
    Place(IDC_STATUS, 50, 181, 695, 45);
    Place(IDC_PRIMARY, 586, 249, 149, 40);
  } else {
    Place(IDC_STATUS, 50, 236, 695, 45);
    Place(IDC_PRIMARY, 50, 294, 170, 40);
  }
}

void LauncherView::Layout() {
  const int height = Height();
  SetWindowPos(window_, nullptr, 0, 0, Px(kWidth), Px(height),
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
  const bool home = page_ == Page::kHome;
  const bool compact = page_ == Page::kCode || page_ == Page::kSharing ||
                       page_ == Page::kHelping;
  PositionState();
  Place(IDC_SETTINGS, 682, 10, 34, 38);
  Place(IDC_MINIMIZE, 717, 10, 34, 38);
  Place(IDC_CLOSE_HOST, 752, 10, 36, 38);
  Place(IDC_PRIVACY, 48, height - 44, 526, 30);
  const int info_width =
      l10n::EffectiveLanguage() == l10n::Language::kEnglish ? 194 : 104;
  Place(IDC_CONNECTION_INFO, 775 - info_width, height - 43, info_width, 30);
  Place(IDC_ROLE_LABEL, 74, 102, 415, 26, !home);
  Place(IDC_SESSION_TITLE, 50, compact ? 135 : 190, 698, 38, !home);
  if (!is_host_) {
    const bool live = page_ == Page::kHelping;
    Place(IDC_EXPIRY, 553, 102, 196, 27, live);
    Place(IDC_SHOW_DESKTOP, 64, 249, 202, 40, live);
    Place(IDC_VIEWER_CHAT, 279, 249, 140, 40, live);
  }
  SendDlgItemMessageW(window_, IDC_STATUS, WM_SETFONT,
                      reinterpret_cast<WPARAM>(
                          page_ == Page::kCode ? hint_.get() : body_.get()),
                      FALSE);
  if (home) {
    LayoutHome();
  } else if (is_host_) {
    LayoutHost();
  } else {
    LayoutViewer();
  }
  auto region =
      CreateRoundRectRgn(0, 0, Px(kWidth) + 1, Px(height) + 1, Px(24), Px(24));
  if (region && !SetWindowRgn(window_, region, FALSE)) {
    DeleteObject(region);
  }
  RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void LauncherView::OpenSettings() {
  RECT r;
  GetWindowRect(GetDlgItem(window_, IDC_SETTINGS), &r);
  TrackPopupMenuEx(GetSubMenu(menu_, 0), TPM_RIGHTALIGN | TPM_TOPALIGN, r.right,
                   r.bottom, window_, nullptr);
}

bool LauncherView::IsCaption(POINT screen) const {
  ScreenToClient(window_, &screen);
  return screen.y >= 0 && screen.y < Px(kHeader) && screen.x < Px(682);
}

void LauncherView::FocusChanged(bool focused) {
  input_focused_ = focused;
  if (page_ == Page::kHome && status_ == Id::kInvalidTwelveDigits) {
    LayoutHome();
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    return;
  }
  RECT field{Px(428), Px(287 + Height() - kHeight), Px(756),
             Px(335 + Height() - kHeight)};
  InvalidateRect(window_, &field, FALSE);
}

}  // namespace remote_desktop
