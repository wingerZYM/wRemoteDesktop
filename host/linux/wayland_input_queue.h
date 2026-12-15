#pragma once

#include <gio/gio.h>

#include <string>

#include "base/containers/circular_deque.h"
#include "base/containers/flat_set.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"

namespace remote_desktop {

// A D-Bus send is not a completion barrier. In particular, short taps can
// have both transitions outstanding in the portal at once. Keep just one key
// transition in flight per session. Pointer events must not pass a modifier.
class WaylandInputQueue {
 public:
  enum class Result { kOk, kError, kTimeout, kOverflow };
  using Reply = base::OnceCallback<void(Result)>;
  using SendKey = base::RepeatingCallback<void(int, bool, Reply)>;

  // The session grant owns the bus and outlives this queue.
  WaylandInputQueue(GDBusConnection* bus, std::string session, Reply fail);
  WaylandInputQueue(SendKey send, Reply fail);
  ~WaylandInputQueue();

  void Key(int code, bool down);
  void Pointer(base::OnceClosure action);

 private:
  void Enqueue(base::OnceClosure action);
  void DispatchKey(int code, bool down);
  void Complete(Result result);
  void Fail(Result result);

  SendKey send_;
  Reply fail_;
  bool waiting_ = false;
  base::flat_set<int> pressed_;
  base::circular_deque<base::OnceClosure> pending_;
  base::WeakPtrFactory<WaylandInputQueue> weak_{this};
};

}  // namespace remote_desktop
