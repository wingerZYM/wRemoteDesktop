#include "remote_desktop/host/linux/wayland_strategy.h"

#include <linux/input-event-codes.h>
#include <signal.h>

#include <algorithm>
#include <cmath>
#include <memory>

#include "base/containers/flat_set.h"
#include "base/threading/sequence_bound.h"
#include "remote_desktop/host/linux/wayland_clipboard.h"
#include "remote_desktop/host/linux/wayland_input_queue.h"
#include "remote_desktop/host/linux/wayland_portal.h"
#include "remote_desktop/shared/clipboard_text.h"
#include "remote_desktop/shared/linux/local_action.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/base/constants.h"
#include "remoting/base/util.h"
#include "remoting/host/desktop_display_info_loader.h"
#include "remoting/host/desktop_display_info_monitor.h"
#include "remoting/host/input_monitor/local_input_monitor.h"
#include "remoting/host/linux/pipewire_capture_stream.h"
#include "remoting/host/linux/pipewire_desktop_capturer.h"
#include "remoting/host/linux/portal_curtain_mode.h"
#include "remoting/host/polling_desktop_display_info_monitor.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/desktop_capturer_proxy.h"
#include "ui/events/keycodes/dom/keycode_converter.h"

namespace remote_desktop {
namespace {
using namespace remoting;

void StopOnInputFailure(WaylandInputQueue::Result result) {
  // A failed reply leaves the keyboard state unknown. Close the portal
  // session instead of guessing which keys to resend or release.
  using Result = WaylandInputQueue::Result;
  Status(result == Result::kTimeout    ? "WAYLAND_INPUT_TIMEOUT"
         : result == Result::kOverflow ? "WAYLAND_INPUT_OVERFLOW"
                                       : "WAYLAND_INPUT_ERROR");
  raise(SIGTERM);
}

class PortalInput final : public InputInjector {
 public:
  PortalInput(std::shared_ptr<const WaylandGrant> grant,
              scoped_refptr<base::SingleThreadTaskRunner> ui)
      : grant_(std::move(grant)),
        ui_(std::move(ui)),
        input_(grant_->bus, grant_->session, base::BindOnce(&StopOnInputFailure)) {}
  void Start(std::unique_ptr<protocol::ClipboardStub> client) override {
    if (client && grant_->clipboard_enabled) {
      clipboard_.emplace(ui_, grant_, std::move(client));
    }
  }
  void InjectClipboardEvent(const protocol::ClipboardEvent& event) override {
    if (clipboard_ && event.mime_type() == kMimeTypeTextUtf8 &&
        event.has_data() && IsValidClipboardText(event.data())) {
      clipboard_.AsyncCall(&WaylandClipboard::Write)
          .WithArgs(ReplaceCrLfByLf(event.data()));
    }
  }
  void InjectTextEvent(const protocol::TextEvent&) override {}
  void InjectTouchEvent(const protocol::TouchEvent&) override {}
  void InjectKeyEvent(const protocol::KeyEvent& key) override {
    if (!key.has_usb_keycode() || !key.has_pressed()) {
      return;
    }
    const int code = ui::KeycodeConverter::DomCodeToEvdevCode(
        ui::KeycodeConverter::UsbKeycodeToDomCode(key.usb_keycode()));
    input_.Key(code, key.pressed());
  }
  void InjectMouseEvent(const protocol::MouseEvent& event) override {
    if (wayland_panel_open.load() &&
        (!event.has_button_down() || event.button_down())) {
      return;
    }
    input_.Pointer(base::BindOnce(&PortalInput::DispatchMouse,
                                  base::Unretained(this), event));
  }

 private:
  void DispatchMouse(const protocol::MouseEvent& event) {
    const char* path = grant_->session.c_str();
    // Permit button-up for an already-held remote button when the panel
    // takes over. Suppress motion, new presses and scroll until it closes.
    const bool paused = wayland_panel_open.load();
    if (paused && (!event.has_button_down() || event.button_down())) {
      return;
    }
    const auto& pos = event.fractional_coordinate();
    if (!paused && pos.has_x() && pos.has_y() && std::isfinite(pos.x()) &&
        std::isfinite(pos.y())) {
      Notify("NotifyPointerMotionAbsolute",
             g_variant_new("(oa{sv}udd)", path, nullptr, grant_->node,
                           std::clamp<double>(pos.x(), 0, 1) *
                               (grant_->logical_width - 1),
                           std::clamp<double>(pos.y(), 0, 1) *
                               (grant_->logical_height - 1)));
    } else if (!paused && (event.has_delta_x() || event.has_delta_y())) {
      Notify("NotifyPointerMotion",
             g_variant_new("(oa{sv}dd)", path, nullptr, double(event.delta_x()),
                           double(event.delta_y())));
    }
    if (event.has_button_down()) {
      int button;
      switch (event.button()) {
        case protocol::MouseEvent::BUTTON_LEFT:
          button = BTN_LEFT;
          break;
        case protocol::MouseEvent::BUTTON_RIGHT:
          button = BTN_RIGHT;
          break;
        case protocol::MouseEvent::BUTTON_MIDDLE:
          button = BTN_MIDDLE;
          break;
        case protocol::MouseEvent::BUTTON_BACK:
          button = BTN_SIDE;
          break;
        case protocol::MouseEvent::BUTTON_FORWARD:
          button = BTN_EXTRA;
          break;
        default:
          return;
      }
      if (!ForwardTransition(pressed_buttons_, button, event.button_down())) {
        return;
      }
      Notify("NotifyPointerButton",
             g_variant_new("(oa{sv}iu)", path, nullptr, button,
                           static_cast<guint>(event.button_down())));
    }
    if (!paused && (event.has_wheel_delta_y() || event.has_wheel_delta_x())) {
      Notify("NotifyPointerAxis",
             g_variant_new("(oa{sv}dd)", path, nullptr,
                           -double(event.wheel_delta_x()),
                           -double(event.wheel_delta_y())));
    }
  }

  // A remote release must correspond to a press this injector actually
  // forwarded. In particular it cannot release a key held by the local user.
  static bool ForwardTransition(base::flat_set<int>& pressed,
                                int code,
                                bool down) {
    if (!down) {
      return pressed.erase(code) != 0;
    }
    if (wayland_panel_open.load()) {
      return false;
    }
    pressed.insert(code);
    return true;
  }
  base::flat_set<int> pressed_buttons_;

  void Notify(const char* method, GVariant* args) {
    g_dbus_connection_call(grant_->bus, "org.freedesktop.portal.Desktop",
                           "/org/freedesktop/portal/desktop",
                           "org.freedesktop.portal.RemoteDesktop", method, args,
                           nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
                           nullptr, nullptr);
  }
  std::shared_ptr<const WaylandGrant> grant_;
  scoped_refptr<base::SingleThreadTaskRunner> ui_;
  base::SequenceBound<WaylandClipboard> clipboard_;
  WaylandInputQueue input_;
};

class SelectedDisplay final : public DesktopDisplayInfoLoader {
 public:
  explicit SelectedDisplay(const WaylandGrant& g)
      : geometry_(g.node, 0, 0, g.width, g.height, 96, 24, true, "共享屏幕") {}
  DesktopDisplayInfo GetCurrentDisplayInfo() override {
    DesktopDisplayInfo info;
    info.AddDisplay(geometry_);
    return info;
  }

 private:
  DisplayGeometry geometry_;
};

// The portal owns the local stop-sharing control and does not expose global
// keyboard monitoring to ordinary Wayland clients.
class PortalLocalMonitor final : public LocalInputMonitor {
 public:
  void StartMonitoringForClientSession(
      base::WeakPtr<ClientSessionControl>) override {}
  void StartMonitoring(PointerMoveCallback,
                       KeyPressedCallback,
                       base::RepeatingClosure) override {}
};
class PortalKeyboardLayout final : public KeyboardLayoutMonitor {
 public:
  void Start() override {}
};

class PortalCursor final : public protocol::MouseCursorMonitor,
                           public CaptureStream::CursorObserver {
 public:
  explicit PortalCursor(base::WeakPtr<CaptureStream> stream)
      : stream_(stream) {}
  void Init(Callback* callback) override {
    callback_ = callback;
    if (stream_) {
      subscription_ = stream_->AddCursorObserver(this);
      OnCursorShapeChanged(stream_.get());
      OnCursorPositionChanged(stream_.get());
    }
  }
  void SetPreferredCaptureInterval(base::TimeDelta) override {}
  void OnCursorShapeChanged(CaptureStream* stream) override {
    auto cursor = stream->CaptureCursor();
    if (cursor) {
      callback_->OnMouseCursor(std::move(cursor));
    }
  }
  void OnCursorPositionChanged(CaptureStream* stream) override {
    auto position = stream->CaptureCursorPosition();
    if (!position || stream->resolution().is_empty()) {
      return;
    }
    protocol::FractionalCoordinate point;
    point.set_screen_id(stream->screen_id());
    point.set_x(std::clamp(static_cast<float>(position->x()) /
                               std::max(1, stream->resolution().width() - 1),
                           0.f, 1.f));
    point.set_y(std::clamp(static_cast<float>(position->y()) /
                               std::max(1, stream->resolution().height() - 1),
                           0.f, 1.f));
    callback_->OnMouseCursorFractionalPosition(point);
  }

 private:
  base::WeakPtr<CaptureStream> stream_;
  raw_ptr<Callback> callback_ = nullptr;
  CaptureStream::CursorObserver::Subscription subscription_;
};

class WaylandStrategy final : public DesktopInteractionStrategy {
 public:
  WaylandStrategy(std::unique_ptr<WaylandGrant> grant,
                  scoped_refptr<base::SingleThreadTaskRunner> ui)
      : grant_(std::move(grant)), ui_(std::move(ui)) {
    stream_.SetPipeWireStream(grant_->node, {grant_->width, grant_->height}, {},
                              grant_->pipewire.get());
    stream_.set_screen_id(grant_->node);
  }
  std::unique_ptr<CurtainMode> CreateCurtainMode(
      base::WeakPtr<ClientSessionControl> control) override {
    return std::make_unique<PortalCurtainMode>(control);
  }
  std::unique_ptr<ActionExecutor> CreateActionExecutor() override {
    return nullptr;
  }
  std::unique_ptr<AudioCapturer> CreateAudioCapturer() override {
    return nullptr;
  }
  std::unique_ptr<DesktopResizer> CreateDesktopResizer() override {
    return nullptr;
  }
  std::unique_ptr<InputInjector> CreateInputInjector() override {
    return std::make_unique<PortalInput>(grant_, ui_);
  }
  std::unique_ptr<DesktopCapturer> CreateVideoCapturer(
      webrtc::ScreenId id) override {
    if (id != grant_->node && id != webrtc::kFullDesktopScreenId) {
      return nullptr;
    }
    auto proxy = std::make_unique<DesktopCapturerProxy>(
        base::SequencedTaskRunner::GetCurrentDefault());
    proxy->set_capturer(
        std::make_unique<PipewireDesktopCapturer>(stream_.GetWeakPtr()));
    return proxy;
  }
  std::unique_ptr<protocol::MouseCursorMonitor> CreateMouseCursorMonitor()
      override {
    return std::make_unique<PortalCursor>(stream_.GetWeakPtr());
  }
  std::unique_ptr<KeyboardLayoutMonitor> CreateKeyboardLayoutMonitor(
      base::RepeatingCallback<void(const protocol::KeyboardLayout&)>) override {
    return std::make_unique<PortalKeyboardLayout>();
  }
  std::unique_ptr<ActiveDisplayMonitor> CreateActiveDisplayMonitor(
      base::RepeatingCallback<void(webrtc::ScreenId)>) override {
    return nullptr;
  }
  std::unique_ptr<DesktopDisplayInfoMonitor> CreateDisplayInfoMonitor()
      override {
    return std::make_unique<PollingDesktopDisplayInfoMonitor>(
        ui_, std::make_unique<SelectedDisplay>(*grant_));
  }
  std::unique_ptr<LocalInputMonitor> CreateLocalInputMonitor() override {
    return std::make_unique<PortalLocalMonitor>();
  }

 private:
  std::shared_ptr<WaylandGrant> grant_;
  scoped_refptr<base::SingleThreadTaskRunner> ui_;
  PipewireCaptureStream stream_;
};

class WaylandFactory final : public DesktopInteractionStrategyFactory {
 public:
  explicit WaylandFactory(scoped_refptr<base::SingleThreadTaskRunner> ui)
      : ui_(std::move(ui)) {}
  void Create(const DesktopEnvironmentOptions&,
              CreateCallback callback) override {
    auto grant = TakeWaylandGrant();
    std::move(callback).Run(
        grant ? std::make_unique<WaylandStrategy>(std::move(grant), ui_)
              : nullptr);
  }

 private:
  scoped_refptr<base::SingleThreadTaskRunner> ui_;
};
}  // namespace

std::unique_ptr<remoting::DesktopInteractionStrategyFactory>
CreateWaylandStrategyFactory(scoped_refptr<base::SingleThreadTaskRunner> ui) {
  return std::make_unique<WaylandFactory>(std::move(ui));
}
}  // namespace remote_desktop
