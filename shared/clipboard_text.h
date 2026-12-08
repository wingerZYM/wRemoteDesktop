#pragma once

#include <cstddef>
#include <string_view>

#include "base/strings/string_util.h"

namespace remote_desktop {
inline constexpr size_t kMaxClipboardBytes = 1024 * 1024;
inline bool IsValidClipboardText(std::string_view text) {
  return text.size() <= kMaxClipboardBytes &&
         text.find('\0') == std::string_view::npos &&
         base::IsStringUTF8AllowingNoncharacters(text);
}
}  // namespace remote_desktop
