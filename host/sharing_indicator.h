#pragma once

#include "remoting/host/host_window.h"

namespace remoting {
std::unique_ptr<HostWindow> CreateAssistSharingIndicator();
std::unique_ptr<HostWindow> CreateAssistContinueWindow();
}  // namespace remoting
