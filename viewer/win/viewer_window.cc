#include "remote_desktop/shared/conversation.h"
#include "remote_desktop/app/support/ui.h"
#include "remote_desktop/shared/video_measurements.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/win/resource_ids.h"
#include "base/strings/utf_string_conversions.h"
#include "remote_desktop/viewer/viewer_window.h"

#include <windows.h>
#include <windowsx.h>

#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file.h"
#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "remote_desktop/viewer/win/quality_menu.h"
#include "remote_desktop/viewer/win/d2d_renderer.h"
#if defined(WRD_NATIVE_VIDEO)
#include "remote_desktop/viewer/win/h264/native_frame.h"
#endif
#include "base/functional/bind.h"
#include "viewer_client.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/win/conversation_panel.h"
#include "remote_desktop/viewer/viewport.h"
#include "remote_desktop/viewer/win/viewer_menu.h"
#include "remote_desktop/viewer/win/viewer_paint.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/input_stub.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"
#include "ui/events/keycodes/dom/keycode_converter.h"

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/editor.h"

namespace loc = remote_desktop::l10n;
namespace support = remote_desktop::support;
namespace diagnostics = remote_desktop::diagnostics;
using loc::Id;
using loc::Wide;

namespace {
using remoting::protocol::MouseEvent;

class Window final : public remote_desktop::ViewerWindow {
 public:
  explicit Window(base::RepeatingClosure quit, bool first_frame)
      : quit_(std::move(quit)), first_frame_(first_frame) {}
  ~Window() override {
    support::CloseWinWindows(hwnd_);
    if (hwnd_)
      DestroyWindow(hwnd_);
  }

  bool Open(remoting::RemotingClient* client) override {
    client_ = client;
    remote_desktop::prefs::SetActions([this] {
      auto actions = remote_desktop::prefs::Screens(client_.get());
      if (client_ && client_->QualityAvailable()) {
        using loc::Tr;
        actions.push_back({{Id::kVideoQuality,
          {Tr(Id::kQualityAuto), Tr(Id::kQualitySmooth), Tr(Id::kQualityDetail), Tr(Id::kQualityNative)},
          static_cast<int>(quality_menu_.selected())},
          [this](int index) { quality_menu_.Choose(index); }});
      }
      return actions;
    });
    auto* cmd = base::CommandLine::ForCurrentProcess();
    if (cmd->GetSwitchValueASCII("viewer-renderer") == "gdi")
      mode_ = kHalftone;
    const auto path = cmd->GetSwitchValuePath("render-log");
    if (!path.empty())
      metrics_ = base::File(path, base::File::FLAG_OPEN_ALWAYS | base::File::FLAG_APPEND);
    if (first_frame_)
      return true;
    client_->SetFileDialogs(base::BindRepeating(&remote_desktop::MakeUploadDialog));
    WNDCLASSW cls{};
    cls.lpfnWndProc = Proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = WRD_VIEWER_WINDOW_CLASS;
    cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(IDI_WRD_APP));
    if (!RegisterClassW(&cls))
      return false;
    hwnd_ = CreateWindowW(
        cls.lpszClassName, base::UTF8ToWide(loc::WindowTitle(Id::kDesktopTitle)).c_str(),
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
        CW_USEDEFAULT, 1000, 680, nullptr, nullptr, cls.hInstance, this);
    if (!hwnd_)
      return false;
    if (!panel_.Create(hwnd_, base::BindRepeating(&Window::SendFile,
                                                  base::Unretained(this))))
      return false;
    HMENU bar = CreateMenu();
    display_menu_ = CreatePopupMenu();
    if (!bar || !display_menu_ ||
        !AppendMenuW(bar, MF_POPUP | MF_GRAYED,
                     reinterpret_cast<UINT_PTR>(display_menu_), Wide(Id::kDisplay))) {
      if (display_menu_) DestroyMenu(display_menu_);
      if (bar) DestroyMenu(bar);
      return false;
    }
    HMENU tools = CreatePopupMenu();
    support::AppendWinMenu(tools);
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(tools), Wide(Id::kAppMenu));
    AppendMenuW(bar, MF_GRAYED | MF_STRING, kResolution, L"");
    AppendMenuW(bar, MF_STRING | MF_RIGHTJUSTIFY, kDisconnect, Wide(Id::kDisconnect));
    if (!remote_desktop::InstallViewerMenu(hwnd_, bar)) {
      DestroyMenu(bar);
      return false;
    }
    DrawMenuBar(hwnd_);
    // Opening is hidden until the first frame. The placeholder window has no
    // relationship to the video area selected by SizeToFrame().
    const auto available = AvailableVideoArea();
    client_->SetVideoViewport(available);
    return true;
  }

  void Pump() override {
    if (hwnd_ && client_) {
      const auto now = base::TimeTicks::Now();
      if (now >= next_feedback_) {
        next_feedback_ = now + base::Milliseconds(100);
        if (!menu_open_)
          quality_menu_.Refresh(hwnd_, client_->QualityAvailable());
        if (client_->FeedbackSupported())
          client_->PollVideoFeedback(VideoVisible(), quality_menu_.selected());
      }
      if (viewport_due_ && base::TimeTicks::Now() >= *viewport_due_) {
        viewport_due_.reset();
        RECT area{};
        if (saw_frame_ && !IsIconic(hwnd_) && GetClientRect(hwnd_, &area)) {
          const remote_desktop::VideoViewport size{static_cast<int>(area.right),
                                                   static_cast<int>(area.bottom)};
          if (size.valid() && size != last_viewport_) {
            last_viewport_ = size;
            client_->SetVideoViewport(size);
          }
        }
      }
      if (metrics_.IsValid() && saw_frame_)
        ReportFrames();
      panel_.Refresh(client_->CanSendFile());
    }
    // Keep feedback, chat and frame delivery running, but do not rebuild
    // or delete a popup while Windows is tracking a selection in it.
    if (hwnd_ && client_ && !menu_open_) {
      HMENU menu = GetMenu(hwnd_);
      loc::RefreshLanguage();
      const bool paused = remote_desktop::ChatChannel::ViewerPaused();
      if (paused_ != paused || language_ != loc::EffectiveLanguage()) {
        paused_ = paused;
        language_ = loc::EffectiveLanguage();
        SetWindowTextW(hwnd_, base::UTF8ToWide(loc::WindowTitle(paused ? Id::kDesktopPaused : Id::kDesktopTitle)).c_str());
        MENUITEMINFOW caption{sizeof(caption)};
        caption.fMask = MIIM_STRING;
        caption.dwTypeData = const_cast<wchar_t*>(Wide(Id::kDisplay));
        SetMenuItemInfoW(menu, 0, TRUE, &caption);
        ModifyMenuW(menu, kDisconnect, MF_BYCOMMAND | MF_STRING | MF_RIGHTJUSTIFY,
                    kDisconnect, Wide(Id::kDisconnect));
        if (GetMenuState(menu, kSend, MF_BYCOMMAND) != UINT(-1))
          ModifyMenuW(menu, kSend, MF_BYCOMMAND | MF_STRING, kSend, Wide(Id::kSendFile));
        support::RefreshWinMenu(GetSubMenu(menu, 1));
        ModifyMenuW(menu, 1, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(GetSubMenu(menu, 1)), Wide(Id::kAppMenu));
        quality_menu_.Refresh(hwnd_, client_->QualityAvailable(), true);
        UpdateDisplayMenu(true);
        DrawMenuBar(hwnd_);
      } else {
        UpdateDisplayMenu();
      }
      const bool online = remote_desktop::Conversation::Get().online();
      if (online || chat_seen_) {
        chat_seen_ = true;
        std::wstring title = Wide(Id::kChat);
        if (panel_.unread())
          title += L" (" + std::to_wstring(panel_.unread()) + L")";
        if (menu_title_ != title) {
          if (GetMenuState(menu, kChat, MF_BYCOMMAND) == UINT(-1))
            InsertMenuW(menu, kDisconnect, MF_BYCOMMAND | MF_STRING | MF_RIGHTJUSTIFY, kChat, title.c_str());
          else
            ModifyMenuW(menu, kChat, MF_BYCOMMAND | MF_STRING | MF_RIGHTJUSTIFY, kChat,
                        title.c_str());
          if (GetMenuState(menu, kSend, MF_BYCOMMAND) != UINT(-1))
            DeleteMenu(menu, kSend, MF_BYCOMMAND);
          menu_title_ = title;
          DrawMenuBar(hwnd_);
        }
      }
      if (!chat_seen_ && client_->upload_available() &&
          GetMenuState(menu, kSend, MF_BYCOMMAND) == UINT(-1) &&
          InsertMenuW(menu, kDisconnect, MF_BYCOMMAND | MF_STRING | MF_RIGHTJUSTIFY, kSend, Wide(Id::kSendFile)))
        DrawMenuBar(hwnd_);
    }
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      // Only measure input queued for the video window. MSG.time and the
      // low 32 bits of GetTickCount64 share a clock and wrap together.
      if (message.hwnd == hwnd_) {
        const UINT msg = message.message;
        const bool key = msg == WM_KEYDOWN || msg == WM_KEYUP ||
                         msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP;
        if (key || msg == WM_MOUSEMOVE || msg == WM_MOUSEWHEEL ||
            msg == WM_MOUSEHWHEEL || msg == WM_LBUTTONDOWN ||
            msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
          diagnostics::InputQueueDelay(
              key, static_cast<DWORD>(GetTickCount64()) - message.time);
        }
      }
      if (support::DispatchWinSettingsMessage(&message)) continue;
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }
  void Detach() override {
    if (menu_open_)
      EndMenu();
    ReleaseInput();
    remote_desktop::prefs::SetActions({});
    client_ = nullptr;
  }
  void OnDisplayChanged() override {
    ReleaseInput();
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    d2d_.reset();
    frame_.reset();
    if (hwnd_) {
      ModifyMenuW(GetMenu(hwnd_), kResolution, MF_BYCOMMAND | MF_GRAYED | MF_STRING,
                  kResolution, L"");
      DrawMenuBar(hwnd_);
    }
    displayed_ = false;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
  }
  void OnConnected() override { remote_desktop::Status("CONNECTED"); }
  void OnConnectionFailed() override { quit_.Run(); }
  void OnDisconnected() override { quit_.Run(); }
  bool saw_frame() const override { return saw_frame_; }
  PixelFormat GetPixelFormat() override { return FORMAT_BGRA; }
  std::unique_ptr<webrtc::DesktopFrame> AllocateFrame(
      const webrtc::DesktopSize& size) override {
    return std::make_unique<webrtc::BasicDesktopFrame>(size,
                                                       webrtc::FOURCC_ARGB);
  }
  void DrawFrame(std::unique_ptr<webrtc::DesktopFrame> frame,
                 base::OnceClosure done) override {
    if (!frame || frame->size().is_empty() || !HasPixels(frame.get())) {
      std::move(done).Run();
      return;
    }
    ++frame_number_;
    remote_desktop::diagnostics::ReceivedFrame(
        frame->size().width(), frame->size().height(), frame_number_);
    if (hwnd_ && (!frame_ || !frame_->size().equals(frame->size()))) {
      const std::wstring size = std::to_wstring(frame->size().width()) + L" × " +
                                std::to_wstring(frame->size().height());
      ModifyMenuW(GetMenu(hwnd_), kResolution, MF_BYCOMMAND | MF_GRAYED | MF_STRING,
                  kResolution, size.c_str());
      DrawMenuBar(hwnd_);
    }
    frame_ = std::move(frame);
    if (!saw_frame_) {
      remote_desktop::Status("FIRST_FRAME " + std::to_string(frame_->size().width()) +
                  "x" + std::to_string(frame_->size().height()));
      saw_frame_ = true;
      if (hwnd_) {
        SizeToFrame();
        ShowWindow(hwnd_, SW_SHOW);
      }
    }
    if (hwnd_)
      InvalidateRect(hwnd_, nullptr, FALSE);
    std::move(done).Run();
    if (first_frame_)
      quit_.Run();
  }

 private:
  static bool HasPixels(webrtc::DesktopFrame* frame) {
#if defined(WRD_NATIVE_VIDEO)
    if (remote_desktop::NativeFrame::From(frame))
      return true;
#endif
    return frame->data() != nullptr;
  }

  bool VideoVisible() const {
    if (!displayed_ || !IsWindowVisible(hwnd_) || IsIconic(hwnd_) ||
        GetForegroundWindow() != hwnd_)
      return false;
    RECT rect{};
    if (!GetClientRect(hwnd_, &rect) || IsRectEmpty(&rect))
      return false;
    // Ignore partially covered windows, including owned dialogs.
    for (int x : {1, 2, 3}) {
      for (int y : {1, 2, 3}) {
        POINT p{rect.right * x / 4, rect.bottom * y / 4};
        if (!ClientToScreen(hwnd_, &p) || WindowFromPoint(p) != hwnd_)
          return false;
      }
    }
    return true;
  }

  void UpdateDisplayMenu(bool force = false) {
    const auto& displays = client_->displays();
    if (!force && menu_revision_ == displays.revision()) return;
    menu_revision_ = displays.revision();
    while (GetMenuItemCount(display_menu_) > 0)
      DeleteMenu(display_menu_, 0, MF_BYPOSITION);
    menu_ids_.clear();
    for (const auto& item : displays.items()) {
      const size_t index = menu_ids_.size();
      if (index > 0xffff - kFirstDisplay) break;
      std::wstring label = base::UTF8ToWide(loc::DisplayLabel(index + 1, item.primary));
      const UINT flags = MF_STRING | (item.id == displays.selected() ? MF_CHECKED : MF_UNCHECKED);
      if (AppendMenuW(display_menu_, flags, kFirstDisplay + index, label.c_str()))
        menu_ids_.push_back(item.id);
    }
    EnableMenuItem(GetMenu(hwnd_), 0, MF_BYPOSITION | (menu_ids_.empty() ? MF_GRAYED : MF_ENABLED));
    DrawMenuBar(hwnd_);
  }

  static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self =
        reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self)
      return self->Handle(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  RECT VideoRect(HWND hwnd) const {
    RECT r{};
    GetClientRect(hwnd, &r);
    if (!frame_ || !r.right || !r.bottom)
      return {};
    const auto size = frame_->size();
    const auto rect = remote_desktop::FitVideo(r.right, r.bottom, size.width(), size.height());
    return {static_cast<LONG>(rect.x), static_cast<LONG>(rect.y),
            static_cast<LONG>(rect.x + rect.width), static_cast<LONG>(rect.y + rect.height)};
  }
  remote_desktop::VideoViewport AvailableVideoArea() const {
    MONITORINFO info{sizeof(info)};
    RECT chrome{};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &info) ||
        !AdjustWindowRectExForDpi(&chrome, GetWindowLongW(hwnd_, GWL_STYLE),
                                 GetMenu(hwnd_) != nullptr,
                                 GetWindowLongW(hwnd_, GWL_EXSTYLE), GetDpiForWindow(hwnd_)))
      return {};
    return {static_cast<int>(info.rcWork.right - info.rcWork.left - (chrome.right - chrome.left)),
            static_cast<int>(info.rcWork.bottom - info.rcWork.top - (chrome.bottom - chrome.top))};
  }
  void SizeToFrame() {
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &info))
      return;
    RECT chrome{};
    if (!AdjustWindowRectExForDpi(
            &chrome, GetWindowLongW(hwnd_, GWL_STYLE), TRUE,
            GetWindowLongW(hwnd_, GWL_EXSTYLE), GetDpiForWindow(hwnd_)))
      return;
    const auto& work = info.rcWork;
    const int extra_width = chrome.right - chrome.left;
    const int extra_height = chrome.bottom - chrome.top;
    const auto frame = frame_->size();
    const auto fit = remote_desktop::FitVideo(
        work.right - work.left - extra_width, work.bottom - work.top - extra_height,
        frame.width(), frame.height());
    if (!fit.width || !fit.height)
      return;
    SetWindowPos(hwnd_, nullptr, work.left + fit.x, work.top + fit.y,
                 fit.width + extra_width, fit.height + extra_height,
                 SWP_NOACTIVATE | SWP_NOZORDER);
  }
  void SendFile() {
    ReleaseInput();
    if (client_ && client_->CanSendFile())
      client_->SendFile();
  }
  void Key(unsigned usb, bool down) {
    if (!client_ || !client_->input() || !usb)
      return;
    remoting::protocol::KeyEvent event;
    event.set_usb_keycode(usb);
    event.set_pressed(down);
    client_->input()->InjectKeyEvent(event);
    if (down)
      keys_.insert(usb);
    else
      keys_.erase(usb);
  }
  void ReleaseInput() {
    while (!keys_.empty()) {
      unsigned key = *keys_.begin();
      keys_.erase(keys_.begin());
      Key(key, false);
    }
    ReleaseButtons();
  }
  void ReleaseButtons() {
    if (client_ && client_->input()) {
      for (auto button : buttons_) {
        MouseEvent event;
        event.set_button(button);
        event.set_button_down(false);
        client_->input()->InjectMouseEvent(event);
      }
    }
    buttons_.clear();
  }
  LRESULT Handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // Local diagnostic runs compare filters without reconnecting or altering input.
    if (metrics_.IsValid() && msg == WM_COMMAND && !lp &&
        wp >= kDirect2d && wp <= kLegacyGdi) {
      d2d_.reset();
      retrying_d2d_ = false;
      mode_ = static_cast<UINT>(wp);
      ResetMetrics();
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    if (msg == WM_ENTERMENULOOP) {
      menu_open_ = true;
      ReleaseInput();
    }
    if (msg == WM_EXITMENULOOP)
      menu_open_ = false;
    if (msg == WM_COMMAND && !lp && support::HandleWinCommand(hwnd, LOWORD(wp)))
      return 0;
    if (msg == WM_COMMAND && !lp && quality_menu_.Handle(LOWORD(wp)))
      return 0;
    if (msg == WM_COMMAND && !lp && LOWORD(wp) >= kFirstDisplay) {
      const size_t index = LOWORD(wp) - kFirstDisplay;
      if (client_ && index < menu_ids_.size())
        client_->SelectScreen(menu_ids_[index]);
      return 0;
    }
    if (msg == WM_INITMENU && client_) {
      EnableMenuItem(GetMenu(hwnd), kSend, MF_BYCOMMAND |
                     (client_->CanSendFile() ? MF_ENABLED : MF_GRAYED));
    }
    if (msg == WM_COMMAND && LOWORD(wp) == kChat) {
      ReleaseInput();
      if (GetCapture() == hwnd)
        ReleaseCapture();
      panel_.Toggle();
      return 0;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == kSend) {
      ReleaseInput();
      if (client_ && client_->CanSendFile() && !client_->SendFile())
        remote_desktop::Status("UPLOAD_ERROR");
      return 0;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == kDisconnect) {
      remote_desktop::Status("LOCAL_DISCONNECT");
      SendMessageW(hwnd, WM_CLOSE, 0, 0);
      return 0;
    }
    if (msg == WM_CLOSE) {
      ReleaseInput();
      quit_.Run();
      return 0;
    }
    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE))
      ReleaseInput();
    if (msg == WM_CAPTURECHANGED)
      ReleaseButtons();
    if (msg == WM_ERASEBKGND)
      return 1;
    if (msg == WM_SIZE || msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED) {
      viewport_due_ = base::TimeTicks::Now() + base::Milliseconds(300);
      InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (msg == WM_DPICHANGED) {
      const auto* rect = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left,
                   rect->bottom - rect->top, SWP_NOACTIVATE | SWP_NOZORDER);
      return 0;
    }
    if (msg == WM_PAINT) {
      PAINTSTRUCT ps;
      bool retry = false;
      HDC dc = BeginPaint(hwnd, &ps);
      if (frame_ && !IsRectEmpty(&ps.rcPaint)) {
        const auto start = base::TimeTicks::Now();
        auto video = VideoRect(hwnd);
        HRESULT hr = S_OK;
        bool gpu_handled = false;
#if defined(WRD_NATIVE_VIDEO)
        if (auto* native = remote_desktop::NativeFrame::From(frame_.get())) {
          if (mode_ == kDirect2d) {
            if (!d2d_)
              d2d_ = std::make_unique<remote_desktop::D2dRenderer>();
            hr = d2d_->PaintNv12(hwnd, video, native->texture(),
                                 native->size().width(), native->size().height());
            gpu_handled = SUCCEEDED(hr);
          }
          if (!gpu_handled) {
            d2d_.reset();
            if (FAILED(hr)) {
              remote_desktop::Status("VIDEO_RENDER_FALLBACK hr=" +
                                     std::to_string(static_cast<unsigned long>(hr)));
            }
            auto copy = native->Fallback();
            if (!copy) {
              EndPaint(hwnd, &ps);
              return 0;
            }
            frame_ = std::move(copy);
          }
        }
#endif
        if (!gpu_handled && mode_ == kDirect2d) {
          if (!d2d_)
            d2d_ = std::make_unique<remote_desktop::D2dRenderer>();
          hr = d2d_->Paint(hwnd, video, frame_->data(), frame_->size().width(),
                           frame_->size().height(), frame_->stride(), frame_number_);
          if (FAILED(hr)) {
            d2d_.reset();
            retry = !retrying_d2d_ && (hr == D2DERR_RECREATE_TARGET ||
                                       hr == DXGI_ERROR_DEVICE_REMOVED ||
                                       hr == DXGI_ERROR_DEVICE_RESET);
            retrying_d2d_ = retry;
            if (!retry) {
              mode_ = kHalftone;
            }
            if (metrics_.IsValid())
              Log(std::string(retry ? "recreate_hr=" : "fallback_hr=") +
                  std::to_string(static_cast<unsigned long>(hr)));
          } else if (hr == S_OK) {
            retrying_d2d_ = false;
          }
        }
        if (mode_ != kDirect2d || retry) {
          PaintViewerFrame(dc, ps.rcPaint, video, frame_->data(),
                           frame_->size().width(), frame_->size().height(),
                           frame_->stride(), mode_ != kLegacyGdi);
          hr = S_OK;
        }
        if (hr == S_OK) {
          const char* renderer = mode_ == kDirect2d && !retry ? "Direct2D" : "GDI";
          if (feedback_serial_ != frame_number_) {
            feedback_serial_ = frame_number_;
            remote_desktop::VideoMeasurements::Get().Present(
                (base::TimeTicks::Now() - start).InMicroseconds(),
                gpu_handled ? 1 : mode_ == kDirect2d && !retry ? 2 : 3);
          }
          diagnostics::PaintedFrame(gpu_handled ? "D3D11" : renderer, frame_number_);
          displayed_ = true;
          if (metrics_.IsValid() && last_painted_frame_ != frame_number_) {
            last_painted_frame_ = frame_number_;
            ++paint_count_;
            if (!draw_us_.empty())
              draw_us_ += ',';
            draw_us_ += std::to_string((base::TimeTicks::Now() - start).InMicroseconds());
          }
        }
      } else if (!frame_)
        FillRect(dc, &ps.rcPaint,
                 static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
      EndPaint(hwnd, &ps);
      if (retry) {
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    if (menu_open_ || !client_ || !client_->input() || !displayed_ || !frame_)
      return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN ||
        msg == WM_SYSKEYUP) {
      if (GetFocus() != hwnd)
        return DefWindowProcW(hwnd, msg, wp, lp);
      if (wp == VK_F4 && (GetKeyState(VK_MENU) & 0x8000))
        return DefWindowProcW(hwnd, msg, wp, lp);
      int scan = (lp >> 16) & 0xff;
      if (lp & (1 << 24))
        scan |= 0xe000;
      auto code = ui::KeycodeConverter::NativeKeycodeToDomCode(scan);
      Key(ui::KeycodeConverter::DomCodeToUsbKeycode(code),
          msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
      return 0;
    }
    const bool wheel = msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL;
    if (wheel || msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN ||
        msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
      RECT r = VideoRect(hwnd);
      if (r.right <= r.left || r.bottom <= r.top)
        return 0;
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      // Wheel coordinates are signed screen pixels, even during a drag.
      if (wheel && !ScreenToClient(hwnd, &p))
        return 0;
      if (!PtInRect(&r, p) && (wheel || GetCapture() != hwnd))
        return 0;
      MouseEvent event;
      // The selected screen ID and the rendered WebRTC stream share one layout
      // entry.
      const auto screen = client_->displays().selected();
      if (!screen)
        return 0;
      auto* pos = event.mutable_fractional_coordinate();
      pos->set_screen_id(*screen);
      pos->set_x(remote_desktop::FractionalPosition(p.x, r.left, r.right - r.left));
      pos->set_y(remote_desktop::FractionalPosition(p.y, r.top, r.bottom - r.top));
      if (wheel) {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (!delta)
          return 0;
        // Preserve sub-detent movement for both pixel and tick consumers.
        const float ticks = static_cast<float>(delta) / WHEEL_DELTA;
        if (msg == WM_MOUSEHWHEEL) {
          event.set_wheel_delta_x(delta);
          event.set_wheel_ticks_x(ticks);
        } else {
          event.set_wheel_delta_y(delta);
          event.set_wheel_ticks_y(ticks);
        }
      } else if (msg != WM_MOUSEMOVE) {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN;
        auto button = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP
                          ? MouseEvent::BUTTON_LEFT
                          : MouseEvent::BUTTON_RIGHT;
        event.set_button(button);
        event.set_button_down(down);
        if (down) {
          SetFocus(hwnd);
          buttons_.insert(button);
          SetCapture(hwnd);
        } else {
          if (!buttons_.erase(button)) return 0;
          if (buttons_.empty() && GetCapture() == hwnd)
            ReleaseCapture();
        }
      }
      client_->input()->InjectMouseEvent(event);
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }
  void Log(const std::string& line) {
    metrics_.WriteAtCurrentPosAndCheck(base::as_byte_span(line + "\n"));
  }
  void ResetMetrics() {
    sample_start_ = base::TimeTicks::Now();
    sample_frame_ = frame_number_;
    last_painted_frame_ = frame_number_;
    paint_count_ = 0;
    draw_us_.clear();
  }
  void ReportFrames() {
    if (sample_start_.is_null()) {
      ResetMetrics();
      return;
    }
    auto elapsed = base::TimeTicks::Now() - sample_start_;
    if (elapsed < base::Seconds(1))
      return;
    Log(std::string(mode_ == kDirect2d ? "d2d" : mode_ == kHalftone ? "halftone" : "legacy") +
        " " + std::to_string(elapsed.InMicroseconds()) + " " +
        std::to_string(frame_number_ - sample_frame_) + " " +
        std::to_string(paint_count_) + " " + draw_us_);
    // Preserve the last painted serial if a decoded frame is still pending.
    const auto previous_paint = last_painted_frame_;
    ResetMetrics();
    last_painted_frame_ = previous_paint;
  }

  enum : UINT { kDirect2d = 710, kHalftone, kLegacyGdi };
  UINT mode_ = kDirect2d;
  bool retrying_d2d_ = false;
  uint64_t frame_number_ = 0;
  std::unique_ptr<remote_desktop::D2dRenderer> d2d_;
  base::File metrics_;
  base::TimeTicks sample_start_;
  uint64_t sample_frame_ = 0;
  uint64_t last_painted_frame_ = 0;
  unsigned paint_count_ = 0;
  std::string draw_us_;
  base::RepeatingClosure quit_;
  remote_desktop::ConversationPanel panel_;
  bool menu_open_ = false;
  bool chat_seen_ = false;
  std::wstring menu_title_;
  static constexpr UINT kResolution = 703;
  static constexpr UINT kDisconnect = 704;
  static constexpr UINT kChat = IDM_WRD_VIEWER_CHAT;
  static constexpr UINT kSend = 701;
  remote_desktop::QualityMenu quality_menu_;
  uint64_t feedback_serial_ = 0;
  base::TimeTicks next_feedback_;
  static constexpr UINT kFirstDisplay = 1000;
  HMENU display_menu_ = nullptr;  // Owned by the window's menu bar.
  std::vector<int64_t> menu_ids_;
  bool paused_ = false;
  loc::Language language_ = loc::Language::kSystem;
  unsigned menu_revision_ = 0;
  bool displayed_ = false;
  const bool first_frame_;
  std::optional<base::TimeTicks> viewport_due_;
  remote_desktop::VideoViewport last_viewport_;
  bool saw_frame_ = false;
  HWND hwnd_ = nullptr;
  raw_ptr<remoting::RemotingClient> client_ = nullptr;
  std::set<unsigned> keys_;
  std::set<MouseEvent::MouseButton> buttons_;
  std::unique_ptr<webrtc::DesktopFrame> frame_;
};
}  // namespace

std::unique_ptr<remote_desktop::ViewerWindow> remote_desktop::CreateViewerWindow(
    base::RepeatingClosure quit, bool first_frame) {
  return std::make_unique<Window>(std::move(quit), first_frame);
}
