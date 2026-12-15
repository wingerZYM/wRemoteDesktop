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

namespace {
jingle_xmpp::QName ViewportName() {
  return {"urn:wrd:viewport:1", "viewport"};
}
}  // namespace

std::unique_ptr<jingle_xmpp::XmlElement> ViewportHandshake::GetNextMessage() {
  if (!sender_ || exchanged_ || !size.valid()) {
    return nullptr;
  }
  exchanged_ = true;
  auto element = std::make_unique<jingle_xmpp::XmlElement>(ViewportName());
  element->SetBodyText(size.Serialize());
  return element;
}

void ViewportHandshake::OnIncomingMessage(const jingle_xmpp::XmlElement& root) {
  if (sender_ || exchanged_) {
    return;
  }
  if (auto* element = root.FirstNamed(ViewportName())) {
    if (auto hint = VideoViewport::Parse(element->BodyText())) {
      size = *hint;
      exchanged_ = true;
    }
  }
}

}  // namespace remote_desktop
