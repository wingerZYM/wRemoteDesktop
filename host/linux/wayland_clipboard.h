#pragma once

#include <gio/gio.h>

#include <memory>
#include <set>
#include <string>

#include "base/files/scoped_file.h"
#include "base/memory/weak_ptr.h"
#include "remote_desktop/host/linux/wayland_portal.h"
#include "remoting/protocol/clipboard_stub.h"

namespace remote_desktop {

// Lives on the GTK/UI sequence. All ownership signals and async completions
// are delivered on its GLib main context.
class WaylandClipboard {
 public:
  WaylandClipboard(std::shared_ptr<const WaylandGrant> grant,
                   std::unique_ptr<remoting::protocol::ClipboardStub> client);
  ~WaylandClipboard();
  void Write(std::string text);

 private:
  void OwnerChanged(GVariant* options);
  void CancelRead();
  void ReadFrom(base::ScopedFD fd);
  void Deliver(std::string text);
  void Transfer(const char* mime, guint serial);
  void WriteTo(guint serial,
               std::shared_ptr<const std::string> text,
               base::ScopedFD fd);
  void WriteDone(guint serial, bool success);

  std::shared_ptr<const WaylandGrant> grant_;
  std::unique_ptr<remoting::protocol::ClipboardStub> client_;
  guint subscription_ = 0;
  GCancellable* read_ = nullptr;
  GCancellable* lifetime_ = g_cancellable_new();
  std::shared_ptr<const std::string> owned_;
  std::set<guint> transfers_;
  base::WeakPtrFactory<WaylandClipboard> read_weak_{this};
  base::WeakPtrFactory<WaylandClipboard> weak_{this};
};
}  // namespace remote_desktop
