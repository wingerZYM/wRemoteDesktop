#pragma once

#include <string>
#include <string_view>

namespace remote_desktop {
// Returns the HTTP status or a negative Chromium network error.
int PublicHttpsPost(std::string_view endpoint, std::string_view path,
                    std::string_view token, std::string_view body,
                    std::string& response);
}  // namespace remote_desktop
