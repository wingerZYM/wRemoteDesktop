#pragma once

#include <memory>

#include "remoting/base/auto_thread_task_runner.h"

namespace ui {
class X11EventSource;
}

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
  std::unique_ptr<ui::X11EventSource> ui_;
};
}  // namespace remote_desktop
