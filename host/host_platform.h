#pragma once

#include <memory>

namespace remoting {
class It2MeHostFactory;
}

namespace remote_desktop {

void InitializeHostPlatform();
std::unique_ptr<remoting::It2MeHostFactory> CreateHostFactory();

}  // namespace remote_desktop
