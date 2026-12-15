#include "remote_desktop/shared/video_viewport.h"

#include "base/strings/string_number_conversions.h"

namespace remote_desktop {

bool VideoViewport::valid() const {
  return width >= 2 && height >= 2 && width <= 16384 && height <= 16384;
}

std::string VideoViewport::Serialize() const {
  return base::NumberToString(width) + "x" + base::NumberToString(height);
}

std::optional<VideoViewport> VideoViewport::Parse(std::string_view text) {
  const auto split = text.find('x');
  VideoViewport size;
  if (text.size() > 11 || split == text.npos ||
      !base::StringToInt(text.substr(0, split), &size.width) ||
      !base::StringToInt(text.substr(split + 1), &size.height) ||
      !size.valid()) {
    return std::nullopt;
  }
  return size;
}

}  // namespace remote_desktop
