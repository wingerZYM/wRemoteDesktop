#pragma once

#include <gio/gio.h>

#include <memory>
#include <string>

#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "remote_desktop/shared/consent_status.h"

namespace remote_desktop {

// The portal restricts the PipeWire file descriptor to the user's selection.
// Keep its session alive until the last capture and input owner has gone away.
struct WaylandGrant {
  WaylandGrant();
  ~WaylandGrant();
  GDBusConnection* bus = nullptr;
  std::string session;
  guint closed = 0;
  bool clipboard_enabled = false;
  base::ScopedFD pipewire;
  uint32_t node = 0;
  int width = 0, height = 0;
  int logical_width = 0, logical_height = 0;
};

// UI-sequence owner of a single interactive request. Destruction withdraws it.
class WaylandPortal {
 public:
  WaylandPortal();
  ~WaylandPortal();
  void Start(base::OnceCallback<void(ConsentStatus)> done);

 private:
  enum class Step { kSession, kDevices, kSources, kStart };
  void Request(Step step);
  void Response(guint code, GVariant* values);
  void Finish(ConsentStatus status);
  std::unique_ptr<WaylandGrant> grant_;
  base::OnceCallback<void(ConsentStatus)> done_;
  guint subscription_ = 0;
  std::string request_;
  Step step_ = Step::kSession;
  base::WeakPtrFactory<WaylandPortal> weak_{this};
};

std::unique_ptr<WaylandGrant> TakeWaylandGrant();
}  // namespace remote_desktop
