#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "remoting/protocol/session_plugin.h"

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

// Optional Jingle attachment, scoped to one session. The receiver only stores
// the hint here. Normal authentication and sharing confirmation start video.
class ViewportHandshake final : public remoting::protocol::SessionPlugin {
 public:
  explicit ViewportHandshake(bool sender) : sender_(sender) {}
  VideoViewport size;
  std::unique_ptr<jingle_xmpp::XmlElement> GetNextMessage() override;
  void OnIncomingMessage(const jingle_xmpp::XmlElement& attachments) override;

 private:
  const bool sender_;
  bool exchanged_ = false;
};

}  // namespace remote_desktop
