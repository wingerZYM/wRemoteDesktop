#pragma once

#include <string_view>

#include "base/memory/scoped_refptr.h"

namespace network {
class SharedURLLoaderFactory;
}

namespace remote_desktop {
// Route the native remoting API requests to the authenticated session endpoint.
scoped_refptr<network::SharedURLLoaderFactory> CreateSignalingUrlLoader(
    scoped_refptr<network::SharedURLLoaderFactory> network_factory,
    std::string_view endpoint);
}  // namespace remote_desktop
