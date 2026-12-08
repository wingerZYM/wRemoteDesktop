#pragma once

#include <gdk/gdkwayland.h>
#include <gtk/gtk.h>
#include <linux/input-event-codes.h>

#include <atomic>

namespace remote_desktop {

// The portal injector never emits this evdev key. On Wayland GDK's
// hardware_keycode is the compositor's evdev code plus the XKB offset.
inline constexpr int kWaylandLocalKey = KEY_F12;
inline bool IsWaylandLocalKey(const GdkEventKey* event) {
  return !event->send_event && event->hardware_keycode == kWaylandLocalKey + 8;
}

// One session per Host subprocess. An open panel owns the pause, including
// when a file chooser, another window, or another application has focus.
inline std::atomic_bool wayland_panel_open{false};

inline bool IsLocalGtkAction() {
  GdkEvent* event = gtk_get_current_event();
  if (!event)
    return false;
  const auto type = event->type;
  GdkDevice* device = gdk_event_get_source_device(event);
  const bool local =
      !event->any.send_event &&
      (type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE ||
       type == GDK_KEY_PRESS || type == GDK_KEY_RELEASE ||
       type == GDK_TOUCH_BEGIN || type == GDK_TOUCH_END) &&
      device &&
      (GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default())
           ? wayland_panel_open.load()
           : (gdk_device_get_device_type(device) != GDK_DEVICE_TYPE_MASTER &&
              !g_strrstr(gdk_device_get_name(device), "XTEST")));
  gdk_event_free(event);
  return local;
}
}  // namespace remote_desktop
