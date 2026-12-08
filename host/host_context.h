#pragma once
#include <memory>
#include <string>
#include "remoting/host/chromoting_host_context.h"
namespace remote_desktop {
std::unique_ptr<remoting::ChromotingHostContext> WithSignalingContext(
    std::unique_ptr<remoting::ChromotingHostContext> upstream,
    std::string der, std::string endpoint);
}
