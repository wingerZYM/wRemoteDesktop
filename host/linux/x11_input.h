#pragma once

#include <memory>

#include "base/task/single_thread_task_runner.h"
#include "remoting/host/input_injector.h"

namespace remote_desktop {
std::unique_ptr<remoting::InputInjector> CreateX11Input(
    scoped_refptr<base::SingleThreadTaskRunner> input,
    scoped_refptr<base::SingleThreadTaskRunner> ui);
}  // namespace remote_desktop
