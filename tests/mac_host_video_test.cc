// Encode a known frame with the Mac Host's software encoder and check the
// transferred bitstream with Windows' WebRTC decoder, independently of TCC.
#include <cstdio>
#include <string>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/files/file_util.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/video/encoded_image.h"

#if BUILDFLAG(IS_MAC)
#include "base/functional/bind.h"
#include "remoting/codec/webrtc_video_encoder_vpx.h"  // nogncheck: is_mac dep
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"
#else
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/video/i420_buffer.h"
#include "third_party/webrtc/api/video/video_frame.h"
#include "third_party/webrtc/api/video_codecs/builtin_video_decoder_factory.h"
#include "third_party/webrtc/api/video_codecs/sdp_video_format.h"
#include "third_party/webrtc/api/video_codecs/video_decoder.h"
#endif

namespace {
constexpr int kWidth = 1280;
constexpr int kHeight = 720;

#if BUILDFLAG(IS_MAC)
void CheckFrame(const base::FilePath& path) {
  auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
      webrtc::DesktopSize(kWidth, kHeight));
  frame->SetFrameDataToBlack();
  const int stride = (kWidth / 2) * webrtc::DesktopFrame::kBytesPerPixel;
  std::vector<uint8_t> white(stride * kHeight, 255);
  frame->CopyPixelsFrom(
      white.data(), stride,
      webrtc::DesktopRect::MakeLTRB(kWidth / 2, 0, kWidth, kHeight));
  frame->mutable_updated_region()->SetRect(
      webrtc::DesktopRect::MakeSize(frame->size()));
  using Encoder = remoting::WebrtcVideoEncoder;
  auto encoder = remoting::WebrtcVideoEncoderVpx::CreateForVP8();
  Encoder::FrameParams params;
  params.bitrate_kbps = 2000;
  params.duration = base::Milliseconds(33);
  params.fps = 30;
  params.key_frame = true;
  std::unique_ptr<Encoder::EncodedFrame> result;
  encoder->Encode(std::move(frame), params,
                  base::BindOnce(
                      [](std::unique_ptr<Encoder::EncodedFrame>* out,
                         Encoder::EncodeResult status,
                         std::unique_ptr<Encoder::EncodedFrame> packet) {
                        EXPECT_TRUE(status == Encoder::EncodeResult::SUCCEEDED);
                        *out = std::move(packet);
                      },
                      &result));
  EXPECT_TRUE(result && result->key_frame && result->data);
  EXPECT_TRUE(result->dimensions.equals(webrtc::DesktopSize(kWidth, kHeight)));
  EXPECT_TRUE(base::WriteFile(
      path,
      std::string_view(reinterpret_cast<const char*>(result->data->data()),
                       result->data->size())));
}
#else
class FrameCheck final : public webrtc::DecodedImageCallback {
 public:
  int32_t Decoded(webrtc::VideoFrame& frame) override {
    EXPECT_EQ(frame.width(), kWidth);
    EXPECT_EQ(frame.height(), kHeight);
    auto pixels = frame.video_frame_buffer()->ToI420();
    EXPECT_TRUE(pixels);
    // Sample one point well inside each half, allowing for VP8 quantization.
    const auto* luma = pixels->DataY();
    EXPECT_LT(*luma, 35);
    // SAFETY: an I420 Y plane has at least width() bytes in its first row.
    EXPECT_GT(UNSAFE_BUFFERS(luma[3 * kWidth / 4]), 215);
    received = true;
    return 0;
  }
  bool received = false;
};

void CheckFrame(const base::FilePath& path) {
  std::string bytes;
  EXPECT_TRUE(base::ReadFileToStringWithMaxSize(path, &bytes, 1024 * 1024));
  webrtc::EncodedImage image;
  image.SetEncodedData(webrtc::EncodedImageBuffer::Create(
      reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
  image.SetFrameType(webrtc::VideoFrameType::kVideoFrameKey);
  auto env = webrtc::CreateEnvironment();
  auto factory = webrtc::CreateBuiltinVideoDecoderFactory();
  auto decoder = factory->Create(env, webrtc::SdpVideoFormat::VP8());
  EXPECT_TRUE(decoder);
  webrtc::VideoDecoder::Settings config;
  config.set_codec_type(webrtc::kVideoCodecVP8);
  config.set_max_render_resolution({kWidth, kHeight});
  EXPECT_TRUE(decoder->Configure(config));
  FrameCheck output;
  EXPECT_EQ(decoder->RegisterDecodeCompleteCallback(&output), 0);
  EXPECT_EQ(decoder->Decode(image, 0), 0);
  EXPECT_TRUE(output.received);
  decoder->Release();
}
#endif
}  // namespace

TEST(MacHostVideoTest, RecordedFrame) {
  base::AtExitManager exit;
  auto path =
      base::CommandLine::ForCurrentProcess()->GetSwitchValuePath("frame");
  EXPECT_TRUE(!path.empty());
  CheckFrame(path);
  std::puts("PASS VP8 1280x720");
  return;
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
