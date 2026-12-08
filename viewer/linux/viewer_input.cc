#include "remote_desktop/viewer/linux/viewer_input.h"

#include "remoting/protocol/input_stub.h"
#include "ui/events/keycodes/dom/keycode_converter.h"

namespace remote_desktop {
namespace {
using remoting::protocol::InputStub;
using remoting::protocol::MouseEvent;

MouseEvent::MouseButton MouseButton(guint number) {
  switch (number) {
    case GDK_BUTTON_PRIMARY:
      return MouseEvent::BUTTON_LEFT;
    case GDK_BUTTON_MIDDLE:
      return MouseEvent::BUTTON_MIDDLE;
    case GDK_BUTTON_SECONDARY:
      return MouseEvent::BUTTON_RIGHT;
    case 8:
      return MouseEvent::BUTTON_BACK;
    case 9:
      return MouseEvent::BUTTON_FORWARD;
    default:
      return MouseEvent::BUTTON_UNDEFINED;
  }
}

void SendKey(InputStub& input, uint32_t usb, bool down) {
  remoting::protocol::KeyEvent key;
  key.set_usb_keycode(usb);
  key.set_pressed(down);
  input.InjectKeyEvent(key);
}

bool SetWheel(const GdkEventScroll& scroll, MouseEvent& mouse) {
  double x = 0, y = 0;
  switch (scroll.direction) {
    case GDK_SCROLL_UP:
      y = 1;
      break;
    case GDK_SCROLL_DOWN:
      y = -1;
      break;
    case GDK_SCROLL_LEFT:
      x = -1;
      break;
    case GDK_SCROLL_RIGHT:
      x = 1;
      break;
    case GDK_SCROLL_SMOOTH:
      x = scroll.delta_x;
      y = -scroll.delta_y;
      break;
  }
  // The Windows injector consumes wheel_delta in units of 120 per detent.
  if (x != 0) {
    mouse.set_wheel_ticks_x(x);
    mouse.set_wheel_delta_x(x * 120);
  }
  if (y != 0) {
    mouse.set_wheel_ticks_y(y);
    mouse.set_wheel_delta_y(y * 120);
  }
  return x != 0 || y != 0;
}
}  // namespace

GtkViewerInput::GtkViewerInput() = default;
GtkViewerInput::~GtkViewerInput() = default;

bool GtkViewerInput::HandleKey(const GdkEventKey& key, InputStub& input) {
  if (key.type == GDK_KEY_PRESS && key.keyval == GDK_KEY_F4 &&
      (key.state & GDK_MOD1_MASK))
    return false;
  const auto code = ui::KeycodeConverter::XkbKeycodeToDomCode(key.hardware_keycode);
  const uint32_t usb = ui::KeycodeConverter::DomCodeToUsbKeycode(code);
  if (!usb)
    return false;
  const bool down = key.type == GDK_KEY_PRESS;
  if (down)
    keys_.insert(usb);
  else if (!keys_.erase(usb))
    return false;
  SendKey(input, usb, down);
  return true;
}

bool GtkViewerInput::Handle(const GdkEvent& event, InputStub* input,
                            std::optional<int64_t> screen, VideoRect video,
                            int backing_scale) {
  if (event.type == GDK_FOCUS_CHANGE && !event.focus_change.in) {
    Release(input);
    return false;
  }
  if (event.type == GDK_GRAB_BROKEN) {
    if (event.grab_broken.keyboard)
      Release(input);
    else
      ReleaseButtons(input);
    return false;
  }
  if (!input)
    return false;
  if (event.type == GDK_KEY_PRESS || event.type == GDK_KEY_RELEASE)
    return HandleKey(event.key, *input);

  MouseEvent mouse;
  const bool down = event.type == GDK_BUTTON_PRESS;
  const bool up = event.type == GDK_BUTTON_RELEASE;
  if (down || up) {
    const auto button = MouseButton(event.button.button);
    if (button == MouseEvent::BUTTON_UNDEFINED ||
        (up && !buttons_.contains(button)))
      return false;
    mouse.set_button(button);
    mouse.set_button_down(down);
  } else if (event.type == GDK_SCROLL) {
    if (!SetWheel(event.scroll, mouse))
      return false;
  } else if (event.type != GDK_MOTION_NOTIFY) {
    // GTK emits an extra double/triple-click notification after the real press.
    return false;
  }

  double x = 0, y = 0;
  if (screen && video.width > 0 && video.height > 0 &&
      gdk_event_get_coords(&event, &x, &y)) {
    const bool inside = x >= video.x && x < video.x + video.width &&
                        y >= video.y && y < video.y + video.height;
    const bool dragging = event.type == GDK_MOTION_NOTIFY && !buttons_.empty();
    if (!inside && !up && !dragging)
      return false;
    auto* pos = mouse.mutable_fractional_coordinate();
    pos->set_screen_id(*screen);
    pos->set_x(FractionalPosition(x, video.x, video.width, backing_scale));
    pos->set_y(FractionalPosition(y, video.y, video.height, backing_scale));
  } else if (!up) {
    return false;
  }

  if (down)
    buttons_.insert(mouse.button());
  if (up)
    buttons_.erase(mouse.button());
  input->InjectMouseEvent(mouse);
  return true;
}

void GtkViewerInput::ReleaseButtons(InputStub* input) {
  if (input) {
    for (auto button : buttons_) {
      MouseEvent mouse;
      mouse.set_button(button);
      mouse.set_button_down(false);
      input->InjectMouseEvent(mouse);
    }
  }
  buttons_.clear();
}

void GtkViewerInput::Release(InputStub* input) {
  if (input) {
    for (uint32_t usb : keys_)
      SendKey(*input, usb, false);
  }
  keys_.clear();
  ReleaseButtons(input);
}
}  // namespace remote_desktop
