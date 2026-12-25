#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "media/parsers/vp9_parser.h"

namespace remote_desktop {

// Keep one parser per hardware encoder. Inter pictures can inherit their
// dimensions from earlier reference slots. A decoder only needs to parse
// the initial keyframe to supply its platform format description.
class Vp9PictureParser {
 public:
  struct Picture {
    int frame_width;
    int frame_height;
    bool is_keyframe;
  };

  std::optional<Picture> Parse(const uint8_t* data, size_t size) {
    if (!data || !size || size > 32u * 1024 * 1024) {
      return std::nullopt;
    }
    // SAFETY: data and size describe one complete, owned encoded buffer.
    parser_.SetStream(UNSAFE_BUFFERS(base::span(data, size)), nullptr);
    media::Vp9FrameHeader header;
    gfx::Size allocation;
    if (parser_.ParseNextFrame(&header, &allocation, nullptr) ==
            media::Vp9Parser::kOk &&
        header.profile == 0 && header.show_frame &&
        !header.show_existing_frame && header.frame_width &&
        header.frame_height && header.frame_width <= 8192 &&
        header.frame_height <= 8192 &&
        header.frame_width * header.frame_height <= 8192 * 4320) {
      Picture picture{static_cast<int>(header.frame_width),
                      static_cast<int>(header.frame_height),
                      header.IsKeyframe()};
      // The remoting packetizer advertises one visible spatial layer.
      if (parser_.ParseNextFrame(&header, &allocation, nullptr) ==
          media::Vp9Parser::kEOStream) {
        return picture;
      }
    }
    parser_.Reset();
    return std::nullopt;
  }

 private:
  media::Vp9Parser parser_;
};

}  // namespace remote_desktop
