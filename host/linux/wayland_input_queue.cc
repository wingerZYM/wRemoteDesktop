#include "remote_desktop/host/linux/wayland_input_queue.h"

#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "remote_desktop/shared/linux/local_action.h"

namespace remote_desktop {

namespace {
using Result = WaylandInputQueue::Result;
using Reply = WaylandInputQueue::Reply;

void SendToPortal(GDBusConnection* bus,
                  const std::string& session,
                  int code,
                  bool down,
                  Reply reply) {
  // GIO completes on the thread-default GLib context. Return to the
  // injector sequence before touching its queue, even during shutdown.
  auto* done = new Reply(base::BindPostTaskToCurrentDefault(std::move(reply)));
  g_dbus_connection_call(
      bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
      "org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeycode",
      g_variant_new("(oa{sv}iu)", session.c_str(), nullptr, code,
                    static_cast<guint>(down)),
      G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
      [](GObject* bus, GAsyncResult* result, gpointer data) {
        std::unique_ptr<Reply> callback(static_cast<Reply*>(data));
        g_autoptr(GError) error = nullptr;
        g_autoptr(GVariant) response = g_dbus_connection_call_finish(
            G_DBUS_CONNECTION(bus), result, &error);
        std::move(*callback).Run(
            response ? Result::kOk
            : g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)
                ? Result::kTimeout
                : Result::kError);
      },
      done);
}

}  // namespace

WaylandInputQueue::WaylandInputQueue(GDBusConnection* bus,
                                     std::string session,
                                     Reply fail)
    : WaylandInputQueue(base::BindRepeating(&SendToPortal,
                                            base::Unretained(bus),
                                            std::move(session)),
                        std::move(fail)) {}

WaylandInputQueue::WaylandInputQueue(SendKey send, Reply fail)
    : send_(std::move(send)), fail_(std::move(fail)) {}

WaylandInputQueue::~WaylandInputQueue() = default;

void WaylandInputQueue::Key(int code, bool down) {
  if (code <= 0 || code == kWaylandLocalKey ||
      (down && wayland_panel_open.load())) {
    return;
  }
  Enqueue(base::BindOnce(&WaylandInputQueue::DispatchKey,
                         base::Unretained(this), code, down));
}

// The injector checks local pause and button ownership again at dispatch.
void WaylandInputQueue::Pointer(base::OnceClosure action) {
  Enqueue(std::move(action));
}

void WaylandInputQueue::Enqueue(base::OnceClosure action) {
  if (!fail_) {
    return;
  }
  if (!waiting_) {
    std::move(action).Run();
    return;
  }
  // Never replay a long backlog or silently discard a release on overload.
  if (pending_.size() >= 256) {
    Fail(Result::kOverflow);
    return;
  }
  pending_.push_back(std::move(action));
}

void WaylandInputQueue::DispatchKey(int code, bool down) {
  if (down) {
    if (wayland_panel_open.load()) {
      return;
    }
    pressed_.insert(code);
  } else if (!pressed_.erase(code)) {
    return;  // Never release a key owned by the local user.
  }
  waiting_ = true;
  send_.Run(code, down,
            base::BindOnce(&WaylandInputQueue::Complete, weak_.GetWeakPtr()));
}

void WaylandInputQueue::Complete(Result result) {
  if (result != Result::kOk) {
    Fail(result);
    return;
  }
  waiting_ = false;
  while (!waiting_ && !pending_.empty()) {
    auto next = std::move(pending_.front());
    pending_.pop_front();
    std::move(next).Run();
  }
}

void WaylandInputQueue::Fail(Result result) {
  weak_.InvalidateWeakPtrs();
  pending_.clear();
  std::move(fail_).Run(result);
}

}  // namespace remote_desktop
