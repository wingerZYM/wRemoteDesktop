#include <cmath>
#include <cstdio>
#include <vector>

#include "base/check.h"
#include "remote_desktop/viewer/linux/viewer_input.h"
#include "remoting/protocol/input_stub.h"

namespace {
using remoting::protocol::KeyEvent;
using remoting::protocol::MouseEvent;

class Recorder final : public remoting::protocol::InputStub {
 public:
  void InjectKeyEvent(const KeyEvent& event) override { keys.push_back(event); }
  void InjectMouseEvent(const MouseEvent& event) override { mouse.push_back(event); }
  void InjectTextEvent(const remoting::protocol::TextEvent&) override {}
  void InjectTouchEvent(const remoting::protocol::TouchEvent&) override {}
  std::vector<KeyEvent> keys;
  std::vector<MouseEvent> mouse;
};
}  // namespace

int main() {
  remote_desktop::GtkViewerInput input;
  Recorder received;
  const auto video = remote_desktop::FitVideo(1000, 800, 1920, 1080);
  CHECK(video.y > 0);
  GdkEvent event{};
  auto send = [&] { return input.Handle(event, &received, 17, video); };
  event.button.type = GDK_BUTTON_PRESS;
  event.button.button = GDK_BUTTON_PRIMARY;
  event.button.x = 500;
  event.button.y = 1;
  CHECK(!send());  // Top letterbox.
  event.button.y = video.y + (video.height - 1) / 2.;
  CHECK(!input.Handle(event, nullptr, 17, video));
  CHECK(!input.Handle(event, &received, std::nullopt, video));
  CHECK(received.mouse.empty());
  CHECK(send());
  const auto position = received.mouse.back().fractional_coordinate();
  CHECK(position.screen_id() == 17 && std::abs(position.x() - 0.5) < 0.002 &&
        std::abs(position.y() - 0.5) < 0.002);
  CHECK(received.mouse.back().button_down());
  event.button.type = GDK_2BUTTON_PRESS;
  CHECK(!send());
  event.motion.type = GDK_MOTION_NOTIFY;
  event.motion.x = -4;
  event.motion.y = 900;
  CHECK(send());
  CHECK(received.mouse.back().fractional_coordinate().x() == 0 &&
        received.mouse.back().fractional_coordinate().y() == 1);
  event.button.type = GDK_BUTTON_RELEASE;
  event.button.button = GDK_BUTTON_PRIMARY;
  CHECK(input.Handle(event, &received, std::nullopt, {}));
  CHECK(!received.mouse.back().button_down() &&
        !received.mouse.back().has_fractional_coordinate());
  CHECK(!send());

  event.scroll.type = GDK_SCROLL;
  event.scroll.x = 500;
  event.scroll.y = 400;
  event.scroll.direction = GDK_SCROLL_DOWN;
  CHECK(send() && received.mouse.back().wheel_delta_y() == -120);
  event.scroll.direction = GDK_SCROLL_SMOOTH;
  event.scroll.delta_x = 0.25;
  event.scroll.delta_y = -0.5;
  CHECK(send() && received.mouse.back().wheel_delta_x() == 30 &&
        received.mouse.back().wheel_delta_y() == 60);

  event.button.type = GDK_BUTTON_PRESS;
  event.button.x = 500;
  event.button.y = 400;
  event.button.button = GDK_BUTTON_SECONDARY;
  CHECK(send() && received.mouse.back().button() == MouseEvent::BUTTON_RIGHT);
  event.key.type = GDK_KEY_PRESS;
  event.key.state = 0;
  event.key.keyval = GDK_KEY_Control_L;
  event.key.hardware_keycode = 37;
  CHECK(send() && received.keys.back().usb_keycode() == 0x700e0);
  event.key.keyval = GDK_KEY_a;
  event.key.hardware_keycode = 38;
  CHECK(send() && received.keys.back().usb_keycode() == 0x70004);
  event.key.type = GDK_KEY_RELEASE;
  CHECK(send() && !received.keys.back().pressed());
  event.grab_broken.type = GDK_GRAB_BROKEN;
  event.grab_broken.keyboard = FALSE;
  CHECK(!send() && !received.mouse.back().button_down());
  CHECK(received.keys.size() == 3);
  event.button.type = GDK_BUTTON_PRESS;
  event.button.button = GDK_BUTTON_MIDDLE;
  event.button.x = 500;
  event.button.y = 400;
  CHECK(send() && received.mouse.back().button() == MouseEvent::BUTTON_MIDDLE);
  event.focus_change.type = GDK_FOCUS_CHANGE;
  event.focus_change.in = FALSE;
  CHECK(!send() && received.keys.size() == 4);
  CHECK(received.mouse.back().button() == MouseEvent::BUTTON_MIDDLE &&
        !received.mouse.back().button_down());
  CHECK(received.keys.back().usb_keycode() == 0x700e0 && !received.keys.back().pressed());
  const auto count = received.mouse.size();
  input.Release(&received);
  CHECK(received.keys.size() == 4 && received.mouse.size() == count);
  std::puts("PASS scaled coordinates, letterbox, drag release, buttons, wheel, Ctrl+A and focus loss");
}
