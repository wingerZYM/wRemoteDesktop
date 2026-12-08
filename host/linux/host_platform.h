#pragma once

#include "remoting/base/auto_thread_task_runner.h"

namespace remote_desktop {
bool IsWaylandHost();
bool OpenLinuxHostDisplay();
bool ClaimLinuxHostDisplay();

class LinuxHostEventSources {
 public:
  explicit LinuxHostEventSources(
      scoped_refptr<remoting::AutoThreadTaskRunner> input);
  ~LinuxHostEventSources();
  void Stop();

 private:
  scoped_refptr<remoting::AutoThreadTaskRunner> input_;
};
}  // namespace remote_desktop
