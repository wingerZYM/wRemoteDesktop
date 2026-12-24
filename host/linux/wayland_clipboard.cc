#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/linux/wayland_clipboard.h"

#include <gio/gunixfdlist.h>
#include <gio/gunixinputstream.h>
#include <gio/gunixoutputstream.h>

#include <algorithm>

#include "base/functional/bind.h"
#include "remote_desktop/shared/clipboard_text.h"
#include "remoting/base/constants.h"
#include "remoting/base/util.h"
#include "remoting/proto/event.pb.h"

namespace remote_desktop {
namespace {
constexpr char kBus[] = "org.freedesktop.portal.Desktop";
constexpr char kPath[] = "/org/freedesktop/portal/desktop";
constexpr char kIface[] = "org.freedesktop.portal.Clipboard";
constexpr const char* kMime[] = {"text/plain;charset=utf-8", "UTF8_STRING",
                                 "text/plain"};

void Call(const WaylandGrant& grant, const char* method, GVariant* args) {
  g_dbus_connection_call(grant.bus, kBus, kPath, kIface, method, args, nullptr,
                         G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr,
                         nullptr);
}

using FdCallback = base::OnceCallback<void(base::ScopedFD)>;
void RequestFd(const WaylandGrant& grant,
               const char* method,
               GVariant* args,
               GCancellable* cancel,
               FdCallback callback) {
  g_dbus_connection_call_with_unix_fd_list(
      grant.bus, kBus, kPath, kIface, method, args, G_VARIANT_TYPE("(h)"),
      G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, cancel,
      [](GObject* bus, GAsyncResult* result, gpointer data) {
        std::unique_ptr<FdCallback> callback(static_cast<FdCallback*>(data));
        g_autoptr(GUnixFDList) list = nullptr;
        g_autoptr(GVariant) reply =
            g_dbus_connection_call_with_unix_fd_list_finish(
                G_DBUS_CONNECTION(bus), &list, result, nullptr);
        base::ScopedFD fd;
        if (reply && list) {
          gint index;
          g_variant_get(reply, "(h)", &index);
          fd.reset(g_unix_fd_list_get(list, index, nullptr));
        }
        std::move(*callback).Run(std::move(fd));
      },
      new FdCallback(std::move(callback)));
}
}  // namespace

WaylandClipboard::WaylandClipboard(
    std::shared_ptr<const WaylandGrant> grant,
    std::unique_ptr<remoting::protocol::ClipboardStub> client)
    : grant_(std::move(grant)), client_(std::move(client)) {
  subscription_ = g_dbus_connection_signal_subscribe(
      grant_->bus, kBus, kIface, nullptr, kPath, nullptr,
      G_DBUS_SIGNAL_FLAGS_NONE,
      [](GDBusConnection*, const char*, const char*, const char*,
         const char* name, GVariant* args, gpointer data) {
        auto* self = static_cast<WaylandClipboard*>(data);
        const char* session;
        g_variant_get_child(args, 0, "&o", &session);
        if (self->grant_->session != session) {
          return;
        }
        if (g_str_equal(name, "SelectionOwnerChanged")) {
          g_autoptr(GVariant) options = g_variant_get_child_value(args, 1);
          self->OwnerChanged(options);
        } else if (g_str_equal(name, "SelectionTransfer")) {
          const char* mime;
          guint serial;
          g_variant_get(args, "(&o&su)", &session, &mime, &serial);
          self->Transfer(mime, serial);
        }
      },
      this, nullptr);
}

WaylandClipboard::~WaylandClipboard() {
  g_dbus_connection_signal_unsubscribe(grant_->bus, subscription_);
  CancelRead();
  weak_.InvalidateWeakPtrs();
  g_cancellable_cancel(lifetime_);
  g_clear_object(&lifetime_);
  while (!transfers_.empty()) {
    WriteDone(*transfers_.begin(), false);
  }
}

void WaylandClipboard::CancelRead() {
  read_weak_.InvalidateWeakPtrs();
  if (read_) {
    g_cancellable_cancel(read_);
    g_clear_object(&read_);
  }
}

void WaylandClipboard::Write(std::string text) {
  if (!prefs::Session().receive_text()) return;
  CancelRead();
  owned_ = std::make_shared<const std::string>(std::move(text));
  GVariantBuilder options;
  g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&options, "{sv}", "mime_types",
                        g_variant_new_strv(kMime, std::size(kMime)));
  Call(*grant_, "SetSelection",
       g_variant_new("(oa{sv})", grant_->session.c_str(), &options));
}

void WaylandClipboard::OwnerChanged(GVariant* options) {
  if (!prefs::Session().send_text()) return;
  CancelRead();
  gboolean ours = FALSE;
  g_variant_lookup(options, "session_is_owner", "b", &ours);
  if (ours) {
    return;
  }
  g_autoptr(GVariant) types =
      g_variant_lookup_value(options, "mime_types", nullptr);
  if (types && g_variant_is_of_type(types, G_VARIANT_TYPE("(as)"))) {
    GVariant* array = g_variant_get_child_value(types, 0);
    g_clear_pointer(&types, g_variant_unref);
    types = array;
  }
  if (!types || !g_variant_is_of_type(types, G_VARIANT_TYPE_STRING_ARRAY)) {
    return;
  }
  g_autofree const gchar** available = g_variant_get_strv(types, nullptr);
  for (const char* mime : kMime) {
    if (g_strv_contains(available, mime)) {
      read_ = g_cancellable_new();
      RequestFd(
          *grant_, "SelectionRead",
          g_variant_new("(os)", grant_->session.c_str(), mime), read_,
          base::BindOnce(&WaylandClipboard::ReadFrom, read_weak_.GetWeakPtr()));
      return;
    }
  }
}

void WaylandClipboard::ReadFrom(base::ScopedFD fd) {
  if (!fd.is_valid()) {
    return;
  }
  struct Read {
    base::WeakPtr<WaylandClipboard> owner;
    std::string buffer;
  };
  auto* op = new Read{read_weak_.GetWeakPtr(),
                      std::string(kMaxClipboardBytes + 1, '\0')};
  g_autoptr(GInputStream) stream = g_unix_input_stream_new(fd.release(), TRUE);
  g_input_stream_read_all_async(
      stream, op->buffer.data(), op->buffer.size(), G_PRIORITY_DEFAULT, read_,
      [](GObject* source, GAsyncResult* result, gpointer data) {
        std::unique_ptr<Read> op(static_cast<Read*>(data));
        gsize bytes = 0;
        if (g_input_stream_read_all_finish(G_INPUT_STREAM(source), result,
                                           &bytes, nullptr) &&
            op->owner && bytes <= kMaxClipboardBytes) {
          op->buffer.resize(bytes);
          op->owner->Deliver(std::move(op->buffer));
        }
      },
      op);
}

void WaylandClipboard::Deliver(std::string text) {
  if (IsValidClipboardText(text)) {
    remoting::protocol::ClipboardEvent event;
    event.set_mime_type(remoting::kMimeTypeTextUtf8);
    event.set_data(remoting::ReplaceCrLfByLf(text));
    client_->InjectClipboardEvent(event);
  }
}

void WaylandClipboard::Transfer(const char* mime, guint serial) {
  if (!transfers_.insert(serial).second) {
    return;
  }
  if (!owned_ || !std::ranges::any_of(kMime, [mime](const char* type) {
        return g_str_equal(type, mime);
      })) {
    WriteDone(serial, false);
    return;
  }
  RequestFd(*grant_, "SelectionWrite",
            g_variant_new("(ou)", grant_->session.c_str(), serial), lifetime_,
            base::BindOnce(&WaylandClipboard::WriteTo, weak_.GetWeakPtr(),
                           serial, owned_));
}

void WaylandClipboard::WriteTo(guint serial,
                               std::shared_ptr<const std::string> text,
                               base::ScopedFD fd) {
  if (!fd.is_valid()) {
    WriteDone(serial, false);
    return;
  }
  struct Write {
    base::WeakPtr<WaylandClipboard> owner;
    guint serial;
    std::shared_ptr<const std::string> text;
  };
  auto* op = new Write{weak_.GetWeakPtr(), serial, std::move(text)};
  g_autoptr(GOutputStream) stream =
      g_unix_output_stream_new(fd.release(), TRUE);
  g_output_stream_write_all_async(
      stream, op->text->data(), op->text->size(), G_PRIORITY_DEFAULT, lifetime_,
      [](GObject* source, GAsyncResult* result, gpointer data) {
        std::unique_ptr<Write> op(static_cast<Write*>(data));
        gsize bytes = 0;
        bool ok = g_output_stream_write_all_finish(G_OUTPUT_STREAM(source),
                                                   result, &bytes, nullptr);
        g_output_stream_close(G_OUTPUT_STREAM(source), nullptr, nullptr);
        if (op->owner) {
          op->owner->WriteDone(op->serial, ok && bytes == op->text->size());
        }
      },
      op);
}

void WaylandClipboard::WriteDone(guint serial, bool success) {
  transfers_.erase(serial);
  Call(*grant_, "SelectionWriteDone",
       g_variant_new("(oub)", grant_->session.c_str(), serial, success));
}
}  // namespace remote_desktop
