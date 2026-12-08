#pragma once

#include <memory>

#include "base/task/single_thread_task_runner.h"
#include "remote_desktop/host/linux/host_platform.h"
#include "remoting/host/desktop_interaction_strategy.h"

namespace remote_desktop {
std::unique_ptr<remoting::DesktopInteractionStrategyFactory>
CreateWaylandStrategyFactory(scoped_refptr<base::SingleThreadTaskRunner> ui);
}  // namespace remote_desktop
