// Headless checks for the platform factories used by the two desktop roles.
#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/process/process_metrics.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "remote_desktop/host/codec/desktop_av1.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/vp9.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "remoting/codec/webrtc_video_encoder_vpx.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/libyuv/include/libyuv/compare.h"
#include "third_party/libyuv/include/libyuv/convert_from_argb.h"
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/video_codecs/builtin_video_decoder_factory.h"
#include "third_party/webrtc/api/video_codecs/video_codec.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"

#if BUILDFLAG(IS_WIN)
#include "remote_desktop/host/win/h264/rate_control.h"
#include "remote_desktop/viewer/win/h264/decoder.h"
#elif BUILDFLAG(IS_MAC)
#include "remote_desktop/viewer/mac/codec/decoder.h"
#else
#include "remote_desktop/viewer/linux/codec/decoder.h"
#endif

namespace remote_desktop {
namespace {
using Encoder = remoting::WebrtcVideoEncoder;
using Codec = webrtc::VideoCodecType;
using Format = webrtc::SdpVideoFormat;
constexpr int kFps = 30;
constexpr uint32_t kFirstRtp = 0xffffc000u;  // Cross wraparound.

auto Viewer(std::optional<unsigned> fail_after = std::nullopt) {
  auto builtin = webrtc::CreateBuiltinVideoDecoderFactory();
#if BUILDFLAG(IS_WIN)
  return WithWindowsVideoDecoders(std::move(builtin), fail_after.value_or(0));
#elif BUILDFLAG(IS_MAC)
  return WithMacVideoDecoders(std::move(builtin), fail_after);
#else
  return WithLinuxVideoDecoders(std::move(builtin), fail_after);
#endif
}

auto Pattern(webrtc::DesktopSize size, int tick) {
  auto frame = std::make_unique<webrtc::BasicDesktopFrame>(size);
  frame->mutable_updated_region()->SetRect(webrtc::DesktopRect::MakeSize(size));
  for (int y = 0; y < size.height(); ++y) {
    // SAFETY: a BasicDesktopFrame row holds width BGRA pixels.
    auto row = UNSAFE_BUFFERS(
        base::span(frame->GetFrameDataAtPos({0, y}), size_t{4} * size.width()));
    const int line = (y + 3 * tick) % 96;
    for (int x = 0; x < size.width(); ++x) {
      const bool ink = line % 16 < 11 && x % 10 < 7 && x < size.width() * 2 / 3;
      const uint8_t value = ink ? 28 : (line < 16 ? 162 : 238);
      row[x * 4] = row[x * 4 + 1] = row[x * 4 + 2] = value;
      row[x * 4 + 3] = 255;
    }
  }
  return frame;
}

std::unique_ptr<Encoder::EncodedFrame> Submit(
    Encoder& encoder,
    std::unique_ptr<webrtc::DesktopFrame> frame,
    bool key,
    int kbps) {
  Encoder::FrameParams params;
  params.key_frame = key;
  params.bitrate_kbps = kbps;
  params.duration = base::Hertz(kFps);
  params.fps = kFps;
  params.clear_active_map = true;
  std::unique_ptr<Encoder::EncodedFrame> result;
  base::RunLoop loop;
  encoder.Encode(
      std::move(frame), params,
      base::BindOnce(
          [](base::RunLoop* loop, std::unique_ptr<Encoder::EncodedFrame>* out,
             Encoder::EncodeResult status,
             std::unique_ptr<Encoder::EncodedFrame> packet) {
            EXPECT_EQ(status, Encoder::EncodeResult::SUCCEEDED);
            *out = std::move(packet);
            loop->Quit();
          },
          &loop, &result));
  loop.Run();
  return result;
}

class Pictures final : public webrtc::DecodedImageCallback {
 public:
  int32_t Decoded(webrtc::VideoFrame& frame) override {
    ++count;
    rtp = frame.rtp_timestamp();
    buffer = frame.video_frame_buffer();
    return WEBRTC_VIDEO_CODEC_OK;
  }
  void Decoded(webrtc::VideoFrame& frame,
               std::optional<int32_t>,
               std::optional<uint8_t> qp) override {
    last_qp = qp;
    Decoded(frame);
  }
  std::optional<uint8_t> last_qp;
  int count = 0;
  uint32_t rtp = 0;
  webrtc::scoped_refptr<webrtc::VideoFrameBuffer> buffer;
};

int32_t Receive(webrtc::VideoDecoder& decoder,
                const Encoder::EncodedFrame& packet,
                int index) {
  webrtc::EncodedImage image;
  image.SetEncodedData(packet.data);
  image.SetRtpTimestamp(kFirstRtp + 3000u * index);
  image.SetFrameType(packet.key_frame
                         ? webrtc::VideoFrameType::kVideoFrameKey
                         : webrtc::VideoFrameType::kVideoFrameDelta);
  return decoder.Decode(image, 0);
}

webrtc::VideoDecoder::Settings Settings(Codec codec) {
  webrtc::VideoDecoder::Settings settings;
  settings.set_number_of_cores(2);
  settings.set_codec_type(codec);
  return settings;
}

// Produce a real keyframe, then simulate a driver returning a damaged frame.
// A failed hardware delta must be re-encoded from the same capture as a key.
class CorruptSecondFrame final : public Encoder {
 public:
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    if (!sent_) {
      sent_ = true;
      encoder_->Encode(std::move(frame), params, std::move(done));
      return;
    }
    auto bad = std::make_unique<EncodedFrame>();
    bad->codec = webrtc::kVideoCodecVP9;
    bad->dimensions = frame->size();
    bad->key_frame = false;
    constexpr uint8_t truncated[] = {0x86};
    bad->data =
        webrtc::EncodedImageBuffer::Create(truncated, sizeof(truncated));
    std::move(done).Run(EncodeResult::SUCCEEDED, std::move(bad));
  }

 private:
  std::unique_ptr<Encoder> encoder_ =
      remoting::WebrtcVideoEncoderVpx::CreateForVP9();
  bool sent_ = false;
};

TEST(CodecAccelerationTest, Vp9ReferenceSizesAndResize) {
  // A good inter picture can inherit its width and height from a reference.
  // Use real libvpx bytes as stand-ins for the driver, independent of GPU.
  diagnostics::Begin(true);
  auto encoder =
      CreateDesktopVp9Encoder(remoting::WebrtcVideoEncoderVpx::CreateForVP9(),
                              remoting::WebrtcVideoEncoderVpx::CreateForVP9());
  for (int i = 0; i < 8; ++i) {
    const webrtc::DesktopSize size =
        i < 4 ? webrtc::DesktopSize(640, 360) : webrtc::DesktopSize(960, 540);
    auto frame = Submit(*encoder, Pattern(size, i), i == 0 || i == 4, 2400);
    ASSERT_TRUE(frame);
    EXPECT_TRUE(frame->dimensions.equals(size));
    EXPECT_EQ(frame->key_frame, i % 4 == 0);
  }
  EXPECT_EQ(diagnostics::Read().fields.count("encoder_fallback"), 0u);
}

TEST(CodecAccelerationTest, Vp9CorruptOutputResendsCaptureAsSoftwareKey) {
  diagnostics::Begin(true);
  auto encoder =
      CreateDesktopVp9Encoder(remoting::WebrtcVideoEncoderVpx::CreateForVP9(),
                              std::make_unique<CorruptSecondFrame>());
  Vp9PictureParser parser;
  for (int i = 0; i < 3; ++i) {
    auto frame = Submit(*encoder, Pattern({640, 360}, i), i == 0, 2400);
    ASSERT_TRUE(frame);
    auto header = parser.Parse(frame->data->data(), frame->data->size());
    ASSERT_TRUE(header);
    EXPECT_EQ(header->is_keyframe, i < 2);
    EXPECT_EQ(frame->profile, 0);
  }
  auto fields = diagnostics::Read().fields;
  EXPECT_EQ(fields["encoder_backend"], "libvpx");
  EXPECT_EQ(fields["encoder_fallback"], "encode-error");
}

void CheckVp9Resize(bool lose_device) {
  diagnostics::Begin(true);
  Pictures pictures;
  auto viewer = lose_device ? Viewer(1) : Viewer();
  auto decoder =
      viewer->Create(webrtc::CreateEnvironment(), Format::VP9Profile0());
  ASSERT_TRUE(decoder && decoder->Configure(Settings(webrtc::kVideoCodecVP9)));
  ASSERT_EQ(decoder->RegisterDecodeCompleteCallback(&pictures), 0);
  auto encoder = remoting::WebrtcVideoEncoderVpx::CreateForVP9();
  bool accelerated = false;
  for (int i = 0; i < 4; ++i) {
    const webrtc::DesktopSize size =
        i < 2 ? webrtc::DesktopSize(640, 360) : webrtc::DesktopSize(960, 540);
    auto frame = Submit(*encoder, Pattern(size, i), i == 0 || i == 2, 2400);
    ASSERT_TRUE(frame);
    const int before = pictures.count;
    const auto result = Receive(*decoder, *frame, i);
    if (lose_device && i == 1 && accelerated) {
      EXPECT_LT(result, 0);
      EXPECT_EQ(pictures.count, before);
      continue;
    }
    ASSERT_GE(result, 0);
    ASSERT_EQ(pictures.count, before + 1);
    EXPECT_EQ(pictures.buffer->width(), size.width());
    EXPECT_EQ(pictures.buffer->height(), size.height());
    EXPECT_EQ(pictures.rtp, kFirstRtp + 3000u * i);
    if (!i) {
      accelerated = decoder->GetDecoderInfo().is_hardware_accelerated;
    }
  }
  EXPECT_EQ(decoder->GetDecoderInfo().is_hardware_accelerated,
            accelerated && !lose_device);
  if (!accelerated || lose_device) {
    EXPECT_EQ(diagnostics::Read().fields["decoder_backend"], "libvpx");
    EXPECT_TRUE(pictures.last_qp.has_value());
  }
  decoder->Release();
}

TEST(CodecAccelerationTest, Vp9DecoderResize) {
  CheckVp9Resize(false);
}

TEST(CodecAccelerationTest, Vp9DecoderLossWaitsForKey) {
  CheckVp9Resize(true);
}

// Compare identical captures, excluding pattern generation, GPU readback and
// quality measurement from latency. CPU covers both roles in this one process.
void Measure(Codec codec,
             const Format& format,
             std::unique_ptr<Encoder> encoder) {
  diagnostics::Begin(true);
  Pictures pictures;
  auto viewer = Viewer();
  auto decoder = viewer->Create(webrtc::CreateEnvironment(), format);
  ASSERT_TRUE(decoder && decoder->Configure(Settings(codec)));
  ASSERT_EQ(decoder->RegisterDecodeCompleteCallback(&pictures), 0);
  auto metrics = base::ProcessMetrics::CreateCurrentProcessMetrics();
  base::TimeDelta cpu;
  std::vector<double> delays;
  double psnr = 0;
  size_t bytes = 0;
  constexpr int frames = 60;
  const webrtc::DesktopSize size(1280, 720);
  std::vector<uint8_t> y(size.width() * size.height());
  for (int i = 0; i < frames; ++i) {
    SCOPED_TRACE(i);
    auto frame = Pattern(size, i);
    ASSERT_EQ(libyuv::ARGBToI400(frame->data(), frame->stride(), y.data(),
                                 size.width(), size.width(), size.height()),
              0);
    pictures.buffer = nullptr;
    const auto start_cpu = metrics->GetCumulativeCPUUsage();
    const auto start = base::TimeTicks::Now();
    auto packet = Submit(*encoder, std::move(frame), i == 0 || i == 40,
                         i < 30 ? 4000 : 2000);
    ASSERT_TRUE(packet);
    ASSERT_EQ(packet->codec, codec);
    if (codec == webrtc::kVideoCodecVP9 && (i == 0 || i == 30)) {
      EXPECT_EQ(diagnostics::Read().fields["encoder_request_bps"],
                i == 0 ? "4000000" : "2000000");
    }
    if (i == 0 || i == 40) {
      EXPECT_TRUE(packet->key_frame);
    }
    ASSERT_GE(Receive(*decoder, *packet, i), 0);
    delays.push_back((base::TimeTicks::Now() - start).InMillisecondsF());
    const auto end_cpu = metrics->GetCumulativeCPUUsage();
    ASSERT_TRUE(start_cpu.has_value() && end_cpu.has_value());
    cpu += *end_cpu - *start_cpu;
    bytes += packet->data->size();
    ASSERT_EQ(pictures.count, i + 1);
    ASSERT_EQ(pictures.rtp, kFirstRtp + 3000u * i);
    ASSERT_TRUE(pictures.buffer);
    auto pixels = pictures.buffer->ToI420();
    ASSERT_TRUE(pixels);
    ASSERT_EQ(pixels->width(), size.width());
    ASSERT_EQ(pixels->height(), size.height());
    psnr +=
        libyuv::CalcFramePsnr(y.data(), size.width(), pixels->DataY(),
                              pixels->StrideY(), size.width(), size.height());
  }
  auto fields = diagnostics::Read().fields;
  EXPECT_EQ(fields["decoder_codec"], format.name);
  EXPECT_EQ(fields["encoder_codec"], format.name);
  const auto totals = diagnostics::ReadEncodedTotals();
  EXPECT_EQ(totals.frames, static_cast<uint64_t>(frames));
  EXPECT_EQ(totals.bytes, bytes);
  EXPECT_GT(psnr / frames, 20.0);
  if (codec == webrtc::kVideoCodecVP9) {
    const auto* cmd = base::CommandLine::ForCurrentProcess();
    if (cmd->HasSwitch("require-vp9-encoder")) {
      EXPECT_EQ(fields["encoder_backend"], "hardware");
      EXPECT_EQ(fields.count("encoder_fallback"), 0u);
    }
    if (cmd->HasSwitch("require-vp9-decoder")) {
      EXPECT_TRUE(decoder->GetDecoderInfo().is_hardware_accelerated);
      EXPECT_EQ(fields.count("decoder_fallback"), 0u);
    }
  }
  std::ranges::sort(delays);
  std::printf(
      "CODEC_SAMPLE codec=%s encoder=%s path=%s decoder=%s frames=%d "
      "cpu_ms_per_frame=%.3f p50_ms=%.3f p95_ms=%.3f psnr_y_db=%.2f "
      "bytes=%zu\n",
      format.name.c_str(), fields["encoder_backend"].c_str(),
      fields["encoder_path"].c_str(), fields["decoder_backend"].c_str(), frames,
      cpu.InMillisecondsF() / frames, delays[frames / 2 - 1],
      delays[frames * 95 / 100 - 1], psnr / frames, bytes);
  decoder->Release();
}

TEST(CodecAccelerationTest, Vp9) {
  Measure(
      webrtc::kVideoCodecVP9, Format::VP9Profile0(),
      CreateDesktopVp9Encoder(remoting::WebrtcVideoEncoderVpx::CreateForVP9()));
}
TEST(CodecAccelerationTest, H264) {
  if (!DesktopH264Format().IsCodecInList(Viewer()->GetSupportedFormats())) {
    GTEST_SKIP() << "No H.264 decoder";
  }
  Measure(webrtc::kVideoCodecH264, DesktopH264Format(),
          CreateDesktopH264Encoder());
}
TEST(CodecAccelerationTest, Av1) {
  Measure(webrtc::kVideoCodecAV1, Format::AV1Profile0(),
          CreateDesktopAv1Encoder(
              std::make_unique<remoting::DesktopVideoEncoderAV1>()));
}
}  // namespace
}  // namespace remote_desktop

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  std::setbuf(stdout, nullptr);
  base::AtExitManager exit;
#if BUILDFLAG(IS_WIN)
  remote_desktop::InitializeWindowsDesktopRateControl();
  base::SingleThreadTaskExecutor executor(base::MessagePumpType::IO);
#else
#if BUILDFLAG(IS_LINUX)
  remote_desktop::InitializeLinuxVea();
#endif
  base::SingleThreadTaskExecutor executor(base::MessagePumpType::DEFAULT);
#endif
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("CodecTest");
  const int result = RUN_ALL_TESTS();
  base::ThreadPoolInstance::Get()->Shutdown();
  return result;
}
