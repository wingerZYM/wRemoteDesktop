#include <array>
#include <cstdio>
#include <memory>

#include "base/command_line.h"
#include "remote_desktop/host/mac/viewport_frame.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
using remote_desktop::VideoViewport;

std::unique_ptr<webrtc::DesktopFrame> Pattern(int width, int height) {
  auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
      webrtc::DesktopSize(width, height));
  frame->SetFrameDataToBlack();
  // All four pixels in each 2x2 cell have the same color. A 2:1 filter
  // should reproduce that color even at the edges of the image.
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      *frame->GetFrameDataAtPos({x, y}) = (x / 2 + y / 2) % 256;
    }
  }
  return frame;
}

void Handshake() {
  remote_desktop::ViewportHandshake sender(true), receiver(false);
  EXPECT_TRUE(!sender.GetNextMessage());
  sender.size = {1920, 1080};
  jingle_xmpp::XmlElement message(jingle_xmpp::QName("test", "attachments"));
  receiver.OnIncomingMessage(message);
  EXPECT_TRUE(!receiver.size.valid());
  message.AddElement(sender.GetNextMessage().release());
  receiver.OnIncomingMessage(message);
  EXPECT_TRUE(receiver.size == sender.size);
  EXPECT_TRUE(!sender.GetNextMessage());
  for (auto malformed : {"", "0x100", "1x1", "2x16385", "100x-9", "3x2x1"}) {
    EXPECT_TRUE(!VideoViewport::Parse(malformed));
  }
}

void Geometry() {
  remote_desktop::ViewportFrames frames;
  auto source = Pattern(3840, 2160);
  const auto* original = source.get();
  EXPECT_TRUE(frames.Prepare(std::move(source), {}).get() == original);
  auto out = frames.Prepare(Pattern(3840, 2160), {1920, 1080});
  EXPECT_TRUE(out && out->size().equals(webrtc::DesktopSize(1920, 1080)));
  EXPECT_TRUE(out->updated_region().Equals(
      webrtc::DesktopRegion(webrtc::DesktopRect::MakeSize(out->size()))));
  for (int y : {0, 313, 1079}) {
    for (int x : {0, 512, 1919}) {
      EXPECT_EQ(*out->GetFrameDataAtPos({x, y}), (x + y) % 256);
    }
  }
  source = Pattern(3840, 2160);
  source->mutable_updated_region()->SetRect(
      webrtc::DesktopRect::MakeLTRB(100, 50, 120, 80));
  out = frames.Prepare(std::move(source), {1920, 1080});
  EXPECT_TRUE(out && !out->updated_region().is_empty());
  EXPECT_TRUE(!out->updated_region().Equals(
      webrtc::DesktopRegion(webrtc::DesktopRect::MakeSize(out->size()))));
  out = frames.Prepare(Pattern(3840, 2160), {2, 2});
  EXPECT_TRUE(out && out->size().equals(webrtc::DesktopSize(56, 32)));
  out = frames.Prepare(Pattern(3840, 2160), {});
  EXPECT_TRUE(out && out->size().equals(webrtc::DesktopSize(3840, 2160)));
  EXPECT_TRUE(out->updated_region().Equals(
      webrtc::DesktopRegion(webrtc::DesktopRect::MakeSize(out->size()))));
  const bool force_fit =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "wrd-viewport-scale") == "fit";
  const VideoViewport cinema_target =
      force_fit ? VideoViewport{1920, 1012} : VideoViewport{2048, 1080};
  for (const auto& [source_size, view, expected] :
       std::array<std::array<VideoViewport, 3>, 3>{{
           {{{4096, 2160}, {1920, 1080}, cinema_target}},
           {{{1080, 1920}, {1280, 720}, {404, 720}}},
           {{{640, 480}, {1920, 1080}, {640, 480}}},
       }}) {
    out = frames.Prepare(Pattern(source_size.width, source_size.height), view);
    EXPECT_TRUE(out && out->size().equals(webrtc::DesktopSize(
                           expected.width, expected.height)));
  }
  EXPECT_EQ(remote_desktop::ViewportBitrateLimit({1920, 1080}, 30), 6220800);
}
}  // namespace

TEST(MacViewportTest, ScaleAndDamage) {
  const auto setting =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "wrd-viewport-scale");
  const bool manual =
      setting == "auto" || setting == "fit" || setting == "native";
  EXPECT_EQ(remote_desktop::ViewportEncodingEnabled(),
            setting.empty() || manual);
  EXPECT_EQ(remote_desktop::UseViewportOnRoute(false), manual);
  EXPECT_EQ(remote_desktop::UseViewportOnRoute(true),
            setting.empty() || manual);
  Handshake();
  if (setting == "native") {
    remote_desktop::ViewportFrames frames;
    EXPECT_TRUE(frames.Prepare(Pattern(3840, 2160), {1920, 1080})
                    ->size()
                    .equals(webrtc::DesktopSize(3840, 2160)));
  } else {
    Geometry();
  }
  std::puts("Viewport handshake, damage and UHD pixel checks passed");
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
