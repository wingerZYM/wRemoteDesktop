#pragma once

#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_executor.h"
#include "base/timer/timer.h"

namespace remote_desktop {
bool LoadMacHostResources();
bool HasMacGraphicSession();
bool HasMacDesktop();
base::SingleThreadTaskExecutor CreateMacHostTaskExecutor(bool has_desktop);
bool HasScreenPermission();
bool HasInputPermission();
enum class MacHostPermission { kScreenRecording, kAccessibility };
void OpenMacHostPermissionSettings(MacHostPermission permission);
void StartMacHostWindowTimer(base::RepeatingTimer& timer,
                             scoped_refptr<base::SequencedTaskRunner> network,
                             base::RepeatingClosure quit);
}  // namespace remote_desktop
