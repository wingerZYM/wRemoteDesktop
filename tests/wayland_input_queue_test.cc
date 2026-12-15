#include "remote_desktop/host/linux/wayland_input_queue.h"

#include <cstdio>
#include <utility>
#include <vector>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "remote_desktop/shared/linux/local_action.h"

namespace {
using Queue = remote_desktop::WaylandInputQueue;
using Result = Queue::Result;
using remote_desktop::wayland_panel_open;

struct Portal {
  Queue MakeQueue() {
    return Queue(base::BindRepeating(&Portal::Send, base::Unretained(this)),
                 base::BindOnce(&Portal::Fail, base::Unretained(this)));
  }
  void Send(int code, bool down, Queue::Reply reply) {
    CHECK(!ack);
    events.push_back(down ? code : -code);
    ack = std::move(reply);
  }
  void Fail(Result result) {
    CHECK(failure == Result::kOk);
    failure = result;
  }
  void Finish(Result result = Result::kOk) { std::move(ack).Run(result); }
  std::vector<int> events;
  Queue::Reply ack;
  Result failure = Result::kOk;
};

// Real GIO messages on a private bus. Deliberately hold the press reply
// while pumping both loops; a release must not even reach the service yet.
void CheckPortalReplies() {
  g_autoptr(GTestDBus) test_bus = g_test_dbus_new(G_TEST_DBUS_NONE);
  g_test_dbus_up(test_bus);
  {
    base::SingleThreadTaskExecutor tasks;
    g_autoptr(GDBusConnection) bus = g_dbus_connection_new_for_address_sync(
        g_test_dbus_get_bus_address(test_bus),
        static_cast<GDBusConnectionFlags>(
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
            G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, nullptr);
    CHECK(bus);
    g_autoptr(GVariant) name = g_dbus_connection_call_sync(
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "RequestName",
        g_variant_new("(su)", "org.freedesktop.portal.Desktop", 0u),
        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    CHECK(name);
    g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(
        "<node><interface name='org.freedesktop.portal.RemoteDesktop'>"
        "<method name='NotifyKeyboardKeycode'><arg type='o'/><arg "
        "type='a{sv}'/>"
        "<arg type='i'/><arg type='u'/></method></interface></node>",
        nullptr);
    CHECK(node);
    struct Service {
      std::vector<int> keys;
      GDBusMethodInvocation* pending = nullptr;
    } service;
    GDBusInterfaceVTable handlers{};
    handlers.method_call = [](GDBusConnection*, const char*, const char*,
                              const char*, const char*, GVariant* args,
                              GDBusMethodInvocation* request, gpointer data) {
      auto& state = *static_cast<Service*>(data);
      CHECK(!state.pending);
      gint code = 0;
      guint down = 0;
      g_variant_get_child(args, 2, "i", &code);
      g_variant_get_child(args, 3, "u", &down);
      state.keys.push_back(down ? code : -code);
      state.pending = request;
    };
    guint id = g_dbus_connection_register_object(
        bus, "/org/freedesktop/portal/desktop", node->interfaces[0], &handlers,
        &service, nullptr, nullptr);
    CHECK(id);
    auto pump = [](auto done) {
      const auto deadline = g_get_monotonic_time() + 6 * G_TIME_SPAN_SECOND;
      do {
        CHECK_LT(g_get_monotonic_time(), deadline);
        g_main_context_iteration(nullptr, false);
        base::RunLoop().RunUntilIdle();
        g_usleep(1000);
      } while (!done());
    };
    for (Result expected : {Result::kOk, Result::kError, Result::kTimeout}) {
      Portal portal;
      Queue queue(bus, "/session",
                  base::BindOnce(&Portal::Fail, base::Unretained(&portal)));
      queue.Key(KEY_R, true);
      queue.Key(KEY_R, false);
      pump([&] { return service.pending; });
      const auto started = g_get_monotonic_time();
      pump([&] { return g_get_monotonic_time() - started >= 20000; });
      CHECK(service.keys == std::vector<int>({KEY_R}));
      auto* request = std::exchange(service.pending, nullptr);
      if (expected == Result::kOk) {
        g_dbus_method_invocation_return_value(request, nullptr);
        pump([&] { return service.pending; });
        CHECK(service.keys == std::vector<int>({KEY_R, -KEY_R}));
        g_dbus_method_invocation_return_value(
            std::exchange(service.pending, nullptr), nullptr);
        bool drained = false;
        queue.Pointer(
            base::BindOnce([](bool* flag) { *flag = true; }, &drained));
        pump([&] { return drained; });
        CHECK(portal.failure == Result::kOk);
      } else {
        if (expected == Result::kError) {
          g_dbus_method_invocation_return_dbus_error(
              request, "org.freedesktop.portal.Error.Failed", "Test error");
        }
        pump([&] { return portal.failure != Result::kOk; });
        if (expected == Result::kTimeout) {
          g_dbus_method_invocation_return_value(request, nullptr);
        }
        CHECK(portal.failure == expected);
        CHECK_EQ(service.keys.size(), 1u);
      }
      service.keys.clear();
    }
    g_dbus_connection_unregister_object(bus, id);
    g_dbus_connection_close_sync(bus, nullptr, nullptr);
  }
  g_test_dbus_down(test_bus);
  std::puts("PASS private portal delayed reply, rejection and timeout");
}
}  // namespace

int main(int argc, char** argv) {
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("private-bus")) {
    CheckPortalReplies();
  }
  {
    Portal portal;
    auto queue = portal.MakeQueue();
    queue.Key(KEY_F12, true);
    queue.Key(KEY_F12, false);
    queue.Key(KEY_W, false);
    CHECK(portal.events.empty());
    queue.Key(KEY_LEFTCTRL, true);
    queue.Key(KEY_W, true);
    queue.Key(KEY_W, false);
    queue.Pointer(base::BindOnce([](Portal* p) { p->events.push_back(0); },
                                 base::Unretained(&portal)));
    queue.Key(KEY_LEFTCTRL, false);
    CHECK(portal.events == std::vector<int>({KEY_LEFTCTRL}));
    portal.Finish();
    CHECK_EQ(portal.events.back(), KEY_W);
    portal.Finish();
    CHECK_EQ(portal.events.back(), -KEY_W);
    portal.Finish();
    portal.Finish();
    CHECK(portal.events ==
          std::vector<int>({KEY_LEFTCTRL, KEY_W, -KEY_W, 0, -KEY_LEFTCTRL}));
    CHECK(!portal.ack);
  }
  {
    Portal portal;
    auto queue = portal.MakeQueue();
    queue.Key(KEY_D, true);
    queue.Key(KEY_R, true);
    wayland_panel_open.store(true);
    queue.Key(KEY_R, false);
    queue.Key(KEY_D, false);
    queue.Key(KEY_W, true);
    portal.Finish();
    wayland_panel_open.store(false);
    portal.Finish();
    CHECK(portal.events == std::vector<int>({KEY_D, -KEY_D}));
  }
  for (auto result : {Result::kTimeout, Result::kError}) {
    Portal portal;
    auto queue = portal.MakeQueue();
    queue.Key(KEY_W, true);
    queue.Key(KEY_W, false);
    portal.Finish(result);
    queue.Key(KEY_R, true);
    CHECK(portal.failure == result);
    CHECK_EQ(portal.events.size(), 1u);
  }
  {
    Portal portal;
    auto queue = portal.MakeQueue();
    queue.Key(KEY_W, true);
    for (int i = 0; i < 512; ++i) {
      queue.Key(KEY_D, true);
    }
    CHECK(portal.failure == Result::kOverflow);
    portal.Finish();
    CHECK_EQ(portal.events.size(), 1u);
  }
  {
    Portal portal;
    {
      auto queue = portal.MakeQueue();
      queue.Key(KEY_W, true);
      queue.Key(KEY_R, true);
    }
    portal.Finish();
    CHECK_EQ(portal.events.size(), 1u);
  }
  std::puts("PASS Wayland input ordering, local pause, failure and shutdown");
}
