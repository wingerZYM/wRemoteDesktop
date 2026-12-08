#pragma once

#include <cstdint>

namespace remote_desktop {
// Same 32-bit SendInput signature used by newer Chromium remoting hosts.
inline constexpr uint32_t kRemoteInputExtraInfo = 0x43524430;
}  // namespace remote_desktop
