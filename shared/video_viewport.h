#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace remote_desktop {

inline constexpr char kViewportCapability[] = "wrd-video-viewport-v1";

struct VideoViewport {
  int width = 0;
  int height = 0;
  bool operator==(const VideoViewport&) const = default;
  bool valid() const;
  std::string Serialize() const;
  static std::optional<VideoViewport> Parse(std::string_view text);
};

}  // namespace remote_desktop
