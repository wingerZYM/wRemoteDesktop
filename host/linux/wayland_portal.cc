#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/linux/wayland_portal.h"

#include <gio/gunixfdlist.h>
#include <signal.h>

#include <algorithm>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/uuid.h"

namespace remote_desktop {
namespace {
constexpr char kBus[] = "org.freedesktop.portal.Desktop";
constexpr char kPath[] = "/org/freedesktop/portal/desktop";
constexpr char kRemote[] = "org.freedesktop.portal.RemoteDesktop";
constexpr char kCast[] = "org.freedesktop.portal.ScreenCast";
constexpr char kRequest[] = "org.freedesktop.portal.Request";
constexpr char kSession[] = "org.freedesktop.portal.Session";

struct PendingGrant {
  base::Lock lock;
  std::unique_ptr<WaylandGrant> value;
};
PendingGrant& Pending() {
  static base::NoDestructor<PendingGrant> pending;
  return *pending;
}

std::string Token() {
  auto token = base::Uuid::GenerateRandomV4().AsLowercaseString();
  std::erase(token, '-');
  return "wrd" + token;
}

void Close(GDBusConnection* bus, const std::string& path, const char* iface) {
  if (!path.empty()) {
    g_dbus_connection_call(bus, kBus, path.c_str(), iface, "Close", nullptr,
                           nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
                           nullptr, nullptr);
  }
}

base::ScopedFD GetFd(const WaylandGrant& grant,
                     const char* iface,
                     const char* method) {
  g_autoptr(GUnixFDList) list = nullptr;
  g_autoptr(GError) error = nullptr;
  g_autoptr(GVariant) result = g_dbus_connection_call_with_unix_fd_list_sync(
      grant.bus, kBus, kPath, iface, method,
      g_variant_new("(oa{sv})", grant.session.c_str(), nullptr),
      G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &list,
      nullptr, &error);
  gint handle;
  if (result && list) {
    g_variant_get(result, "(h)", &handle);
    return base::ScopedFD(g_unix_fd_list_get(list, handle, nullptr));
  }
  LOG(ERROR) << method << ": " << (error ? error->message : "missing fd list");
  return {};
}
}  // namespace

WaylandGrant::WaylandGrant() = default;

WaylandGrant::~WaylandGrant() {
  if (closed) {
    g_dbus_connection_signal_unsubscribe(bus, closed);
  }
  if (bus) {
    Close(bus, session, kSession);
    g_object_unref(bus);
  }
}

std::unique_ptr<WaylandGrant> TakeWaylandGrant() {
  base::AutoLock lock(Pending().lock);
  return std::move(Pending().value);
}

WaylandPortal::WaylandPortal() = default;
WaylandPortal::~WaylandPortal() {
  if (subscription_) {
    g_dbus_connection_signal_unsubscribe(grant_->bus, subscription_);
  }
  if (grant_) {
    Close(grant_->bus, request_, kRequest);
  }
}

void WaylandPortal::Start(base::OnceCallback<void(ConsentStatus)> done) {
  done_ = std::move(done);
  grant_ = std::make_unique<WaylandGrant>();
  grant_->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  if (!grant_->bus) {
    Finish(ConsentStatus::kNoDesktop);
    return;
  }
  Request(Step::kSession);
}

void WaylandPortal::Request(Step step) {
  step_ = step;
  std::string sender = g_dbus_connection_get_unique_name(grant_->bus);
  sender.erase(0, 1);
  std::replace(sender.begin(), sender.end(), '.', '_');
  auto token = Token();
  request_ = std::string(kPath) + "/request/" + sender + "/" + token;
  GVariantBuilder options;
  g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&options, "{sv}", "handle_token",
                        g_variant_new_string(token.c_str()));
  const char* iface = kRemote;
  const char* method;
  GVariant* args;
  if (step == Step::kSession) {
    method = "CreateSession";
    auto session_token = Token();
    grant_->session =
        std::string(kPath) + "/session/" + sender + "/" + session_token;
    g_variant_builder_add(&options, "{sv}", "session_handle_token",
                          g_variant_new_string(session_token.c_str()));
    args = g_variant_new("(a{sv})", &options);
  } else if (step == Step::kStart) {
    method = "Start";
    args = g_variant_new("(osa{sv})", grant_->session.c_str(), "", &options);
  } else {
    const bool sources = step == Step::kSources;
    method = sources ? "SelectSources" : "SelectDevices";
    iface = sources ? kCast : kRemote;
    g_variant_builder_add(&options, "{sv}", "types",
                          g_variant_new_uint32(sources ? 1 : 3));
    if (sources) {
      g_variant_builder_add(&options, "{sv}", "cursor_mode",
                            g_variant_new_uint32(4));
    }
    args = g_variant_new("(oa{sv})", grant_->session.c_str(), &options);
  }
  subscription_ = g_dbus_connection_signal_subscribe(
      grant_->bus, kBus, kRequest, "Response", request_.c_str(), nullptr,
      G_DBUS_SIGNAL_FLAGS_NONE,
      [](GDBusConnection*, const char*, const char*, const char*, const char*,
         GVariant* args, gpointer data) {
        guint code;
        g_autoptr(GVariant) values = nullptr;
        g_variant_get(args, "(u@a{sv})", &code, &values);
        static_cast<WaylandPortal*>(data)->Response(code, values);
      },
      this, nullptr);
  using Call = std::pair<base::WeakPtr<WaylandPortal>, std::string>;
  g_dbus_connection_call(
      grant_->bus, kBus, kPath, iface, method, args, G_VARIANT_TYPE("(o)"),
      G_DBUS_CALL_FLAGS_NONE, 10000, nullptr,
      [](GObject* bus, GAsyncResult* res, gpointer data) {
        std::unique_ptr<Call> call(static_cast<Call*>(data));
        g_autoptr(GError) error = nullptr;
        g_autoptr(GVariant) reply =
            g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), res, &error);
        if (!call->first || call->first->request_ != call->second) {
          return;
        }
        const gchar* handle = nullptr;
        if (reply) {
          g_variant_get(reply, "(&o)", &handle);
        }
        if (!handle || handle != call->second) {
          LOG(ERROR) << "Wayland portal: "
                     << (error ? error->message : "unexpected request handle");
          auto status = ConsentStatus::kDialogFailed;
          if (g_error_matches(error, G_DBUS_ERROR,
                              G_DBUS_ERROR_ACCESS_DENIED)) {
            status = ConsentStatus::kPermissionsRequired;
          } else if (g_error_matches(error, G_DBUS_ERROR,
                                     G_DBUS_ERROR_SERVICE_UNKNOWN) ||
                     g_error_matches(error, G_DBUS_ERROR,
                                     G_DBUS_ERROR_UNKNOWN_METHOD) ||
                     g_error_matches(error, G_DBUS_ERROR,
                                     G_DBUS_ERROR_UNKNOWN_INTERFACE)) {
            status = ConsentStatus::kNoDesktop;
          }
          call->first->Finish(status);
        }
      },
      new Call(weak_.GetWeakPtr(), request_));
}

void WaylandPortal::Response(guint code, GVariant* values) {
  g_dbus_connection_signal_unsubscribe(grant_->bus, subscription_);
  subscription_ = 0;
  request_.clear();
  if (code != 0) {
    Finish(code == 1 ? ConsentStatus::kDeclined : ConsentStatus::kDialogFailed);
    return;
  }
  switch (step_) {
    case Step::kSession: {
      const char* handle = nullptr;
      if ((!g_variant_lookup(values, "session_handle", "&s", &handle) &&
           !g_variant_lookup(values, "session_handle", "&o", &handle)) ||
          grant_->session != handle) {
        Finish(ConsentStatus::kDialogFailed);
        return;
      }
      Request(Step::kDevices);
      return;
    }
    case Step::kDevices:
      Request(Step::kSources);
      return;
    case Step::kSources: {
      if (!prefs::Session().send_text() && !prefs::Session().receive_text()) {
        Request(Step::kStart);
        return;
      }
      // This optional capability must be requested before the system picker.
      using Weak = base::WeakPtr<WaylandPortal>;
      g_dbus_connection_call(
          grant_->bus, kBus, kPath, "org.freedesktop.portal.Clipboard",
          "RequestClipboard", g_variant_new("(oa{sv})", grant_->session.c_str(), nullptr),
          G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
          [](GObject* bus, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Weak> self(static_cast<Weak*>(data));
            g_autoptr(GVariant) reply =
                g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), result, nullptr);
            if (*self) {
              (*self)->grant_->clipboard_enabled = !!reply;
              (*self)->Request(Step::kStart);
            }
          }, new Weak(weak_.GetWeakPtr()));
      return;
    }
    case Step::kStart: {
      gboolean allowed = FALSE;
      g_variant_lookup(values, "clipboard_enabled", "b", &allowed);
      grant_->clipboard_enabled &= !!allowed;
      break;
    }
  }
  guint devices = 0;
  g_autoptr(GVariant) streams =
      g_variant_lookup_value(values, "streams", G_VARIANT_TYPE("a(ua{sv})"));
  if (!streams || g_variant_n_children(streams) != 1) {
    LOG(ERROR) << "Wayland portal: no single monitor was selected";
    Finish(ConsentStatus::kNoDesktop);
    return;
  }
  if (!g_variant_lookup(values, "devices", "u", &devices) ||
      (devices & 3) != 3) {
    LOG(ERROR)
        << "Wayland portal: keyboard and pointer access were not both granted";
    Finish(ConsentStatus::kPermissionsRequired);
    return;
  }
  g_autoptr(GVariant) props = nullptr;
  g_variant_get_child(streams, 0, "(u@a{sv})", &grant_->node, &props);
  if (!g_variant_lookup(props, "size", "(ii)", &grant_->width,
                        &grant_->height) ||
      grant_->width <= 0 || grant_->height <= 0) {
    Finish(ConsentStatus::kNoDesktop);
    return;
  }
  grant_->logical_width = grant_->width;
  grant_->logical_height = grant_->height;
  int lw, lh;
  if (g_variant_lookup(props, "logical_size", "(ii)", &lw, &lh) && lw > 0 &&
      lh > 0) {
    grant_->logical_width = lw;
    grant_->logical_height = lh;
  }
  grant_->pipewire = GetFd(*grant_, kCast, "OpenPipeWireRemote");
  if (!grant_->pipewire.is_valid()) {
    Finish(ConsentStatus::kPermissionsRequired);
    return;
  }
  grant_->closed = g_dbus_connection_signal_subscribe(
      grant_->bus, kBus, kSession, "Closed", grant_->session.c_str(), nullptr,
      G_DBUS_SIGNAL_FLAGS_NONE,
      [](GDBusConnection*, const char*, const char*, const char*, const char*,
         GVariant*, gpointer) {
        // Reuse the session child's graceful StopRequested path.
        raise(SIGTERM);
      },
      nullptr, nullptr);
  {
    base::AutoLock lock(Pending().lock);
    Pending().value = std::move(grant_);
  }
  Finish(ConsentStatus::kAccepted);
}

void WaylandPortal::Finish(ConsentStatus status) {
  std::move(done_).Run(status);
}
}  // namespace remote_desktop
