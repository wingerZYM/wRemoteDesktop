// Exercise the Host's negotiated WebRTC factory without a graphical session.
#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "build/build_config.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "testing/gtest/include/gtest/gtest.h"
#if BUILDFLAG(IS_MAC)
#include <VideoToolbox/VideoToolbox.h>

#include "remote_desktop/tests/h264_stop_check.h"
#include "remote_desktop/viewer/mac/codec/decoder.h"
#include "remote_desktop/viewer/mac/codec/vt_session.h"
#else
#include "remote_desktop/viewer/linux/codec/decoder.h"
#include "remote_desktop/viewer/linux/codec/h264_dpb.h"
#endif

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/threading/platform_thread.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/tests/av1_rtp.h"
#include "remote_desktop/tests/vea_rate_check.h"
#include "remoting/protocol/webrtc_video_encoder_factory.h"
#include "remoting/protocol/webrtc_video_frame_adapter.h"
#include "third_party/openh264/src/codec/api/wels/codec_api.h"
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/video_codecs/builtin_video_decoder_factory.h"
#include "third_party/webrtc/api/video_codecs/video_codec.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

#if BUILDFLAG(IS_MAC)
namespace remote_desktop::test {
H264StopStream::H264StopStream() = default;
H264StopStream::~H264StopStream() = default;
}  // namespace remote_desktop::test
#endif

namespace {
#if BUILDFLAG(IS_MAC)
void CheckPixelAperture() {
  // An 8x8 full-range NV12 buffer with a 5x3 aperture. The luma pattern
  // distinguishes top-down addressing from Core Video's lower-left origin.
  base::apple::ScopedCFTypeRef<CVPixelBufferRef> buffer;
  EXPECT_EQ(CVPixelBufferCreate(nullptr, 8, 8,
                                kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
                                nullptr, buffer.InitializeInto()),
            kCVReturnSuccess);
  const CFStringRef keys[] = {kCVImageBufferCleanApertureWidthKey,
                              kCVImageBufferCleanApertureHeightKey,
                              kCVImageBufferCleanApertureHorizontalOffsetKey,
                              kCVImageBufferCleanApertureVerticalOffsetKey};
  // The half-pixel center offsets locate integer edges in an even-sized buffer.
  double values[] = {5, 3, 0.5, 0.5};
  base::apple::ScopedCFTypeRef<CFMutableDictionaryRef> aperture(
      CFDictionaryCreateMutable(nullptr, 4, &kCFTypeDictionaryKeyCallBacks,
                                &kCFTypeDictionaryValueCallBacks));
  for (size_t i = 0; i < std::size(values); ++i) {
    base::apple::ScopedCFTypeRef<CFNumberRef> n(
        CFNumberCreate(nullptr, kCFNumberDoubleType, &base::span(values)[i]));
    CFDictionarySetValue(aperture.get(), base::span(keys)[i], n.get());
  }
  CVBufferSetAttachment(buffer.get(), kCVImageBufferCleanApertureKey,
                        aperture.get(), kCVAttachmentMode_ShouldPropagate);
  const auto rect = CVImageBufferGetCleanRect(buffer.get());
  EXPECT_EQ(rect.size.width, 5);
  EXPECT_EQ(rect.size.height, 3);
  EXPECT_EQ(CVPixelBufferLockBaseAddress(buffer.get(), 0), kCVReturnSuccess);
  for (size_t plane = 0; plane < 2; ++plane) {
    auto stride = CVPixelBufferGetBytesPerRowOfPlane(buffer.get(), plane);
    auto* base = static_cast<uint8_t*>(
        CVPixelBufferGetBaseAddressOfPlane(buffer.get(), plane));
    // SAFETY: Only bytes in the locked plane are accessed.
    auto data = UNSAFE_BUFFERS(base::span(
        base, stride * CVPixelBufferGetHeightOfPlane(buffer.get(), plane)));
    std::ranges::fill(data, plane ? 128 : 0);
    if (!plane) {
      const size_t bottom = 8 - rect.origin.y - 1;
      data[bottom * stride + static_cast<size_t>(rect.origin.x) + 4] = 255;
    }
  }
  CVPixelBufferUnlockBaseAddress(buffer.get(), 0);
  auto pixels = remote_desktop::MacVTDecodeSession::CopyPixels(buffer.get());
  EXPECT_TRUE(pixels && pixels->width() == 5 && pixels->height() == 3);
  EXPECT_EQ(*pixels->DataY(), 16);
  // SAFETY: (4,2) is the last pixel in the checked 5x3 output.
  EXPECT_EQ(UNSAFE_BUFFERS(pixels->DataY()[2 * pixels->StrideY() + 4]), 235);
  EXPECT_EQ(*pixels->DataU(), 128);
  EXPECT_EQ(*pixels->DataV(), 128);
}
#elif BUILDFLAG(IS_LINUX)
void CheckVaOutputSlot() {
  // 1080p Main, POC type 2, two references, zero reorder and a two-slot
  // DPB. The following PPS must survive verbatim. Byte 17 ends the VUI.
  uint8_t input[]{0, 0,    0, 1,    0x67, 0x4d, 0,    0x28, 0xdb,
                  1, 0xe0, 8, 0x9a, 1,    0xb4, 0x11, 8,    0xdc,
                  0, 0,    1, 0x68, 0xce, 0x3c, 0x80};
  webrtc::EncodedImage image;
  image.SetEncodedData(
      webrtc::EncodedImageBuffer::Create(input, sizeof(input)));
  auto adjusted = remote_desktop::PrepareVaH264Keyframe(image);
  EXPECT_TRUE(adjusted && adjusted->size() == sizeof(input));
  input[17] = 0xc9;  // Same SPS with max_dec_frame_buffering = 3.
  EXPECT_TRUE(std::equal(std::begin(input), std::end(input), adjusted->data()));
  image.SetEncodedData(std::move(adjusted));
  EXPECT_TRUE(
      !remote_desktop::PrepareVaH264Keyframe(image));  // Already has room.
  input[17] = 0xdc;
  input[7] = 31;  // Level 3.1 cannot allocate a third 1080p picture.
  image.SetEncodedData(
      webrtc::EncodedImageBuffer::Create(input, sizeof(input)));
  EXPECT_TRUE(!remote_desktop::PrepareVaH264Keyframe(image));
}
#endif

// Deliberately drop the first IDR and a later requested IDR. Their retries
// must use the latest capture, with the full frame marked dirty.
class SkipProbe final : public remoting::WebrtcVideoEncoder {
 public:
  explicit SkipProbe(bool always) : always_(always) {}
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    ++count_;
    EXPECT_EQ(frame->data()[0], count_);
    EXPECT_TRUE(params.key_frame);
    if (count_ > 1 && (always_ || count_ % 2 == 0)) {
      EXPECT_TRUE(frame->updated_region().Equals(
          webrtc::DesktopRegion(webrtc::DesktopRect::MakeSize(frame->size()))));
    }
    if (always_ || count_ % 2 != 0) {
      std::move(done).Run(EncodeResult::SUCCEEDED, nullptr);
      return;
    }
    auto packet = std::make_unique<EncodedFrame>();
    packet->codec = webrtc::kVideoCodecH264;
    packet->dimensions = frame->size();
    packet->key_frame = true;
    packet->quantizer = 0;
    packet->data = webrtc::EncodedImageBuffer::Create(1);
    std::move(done).Run(EncodeResult::SUCCEEDED, std::move(packet));
  }

 private:
  const bool always_;
  int count_ = 0;
};

void CheckKeyDrops(bool always) {
  using Encoder = remoting::WebrtcVideoEncoder;
  auto encoder = remote_desktop::CreateDesktopH264Encoder(
      std::make_unique<SkipProbe>(always));
  for (int i = 1; i <= (always ? 5 : 4); ++i) {
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(320, 180));
    frame->SetFrameDataToBlack();
    frame->data()[0] = i;
    Encoder::FrameParams params;
    params.key_frame = i == 1 || (!always && i == 3);
    params.fps = 30;
    params.duration = base::Hertz(30);
    params.bitrate_kbps = 1000;
    base::RunLoop loop;
    base::OneShotTimer deadline;
    deadline.Start(FROM_HERE, base::Seconds(5), loop.QuitClosure());
    bool completed = false;
    encoder->Encode(
        std::move(frame), params,
        base::BindOnce(
            [](int i, bool always, bool* completed, base::OnceClosure quit,
               Encoder::EncodeResult result,
               std::unique_ptr<Encoder::EncodedFrame> packet) {
              EXPECT_TRUE(result == Encoder::EncodeResult::SUCCEEDED);
              if (always ? i == 5 : i % 2 == 0) {
                ASSERT_TRUE(packet && packet->key_frame && packet->data);
                EXPECT_EQ(packet->data->size() > 1, always);
              } else {
                EXPECT_TRUE(!packet);
              }
              *completed = true;
              std::move(quit).Run();
            },
            i, always, &completed, loop.QuitClosure()));
    loop.Run();
    EXPECT_TRUE(completed);
  }
  std::puts("PASS H264 skipped IDR retry and bounded fallback");
}

// Simulate a VEA that fails after a keyframe, then a compatibility encoder
// that fails on the next delta. Both retries must re-encode the original frame.
struct RetryState {
  int primary_calls = 0;
  int secondary_calls = 0;
  int completions = 0;
  remoting::WebrtcVideoEncoder::EncodeCallback delayed;
};

class RetryProbe final : public remoting::WebrtcVideoEncoder {
 public:
  RetryProbe(std::shared_ptr<RetryState> state, bool primary, bool stall)
      : state_(std::move(state)), primary_(primary), stall_(stall) {}

  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    int call = primary_ ? ++state_->primary_calls : ++state_->secondary_calls;
    if (call == 2) {
      EXPECT_TRUE(!params.key_frame);
      if (stall_) {
        state_->delayed = std::move(done);
        return;
      }
      std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      return;
    }
    EXPECT_EQ(call, 1);
    EXPECT_TRUE(params.key_frame);
    if (!primary_) {
      EXPECT_TRUE(params.clear_active_map);
      EXPECT_TRUE(frame->updated_region().Equals(
          webrtc::DesktopRegion(webrtc::DesktopRect::MakeSize(frame->size()))));
      EXPECT_EQ(frame->data()[0], 2);
      if (state_->delayed) {
        // Arrives after the timeout, while the retry is in flight.
        std::move(state_->delayed).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      }
    }
    auto packet = std::make_unique<EncodedFrame>();
    packet->codec = webrtc::kVideoCodecH264;
    packet->dimensions = frame->size();
    packet->key_frame = true;
    packet->quantizer = 0;
    packet->data = webrtc::EncodedImageBuffer::Create(1);
    std::move(done).Run(EncodeResult::SUCCEEDED, std::move(packet));
  }

 private:
  std::shared_ptr<RetryState> state_;
  const bool primary_;
  const bool stall_;
};

void CheckEncoderRetry(bool stall) {
  using Encoder = remoting::WebrtcVideoEncoder;
  auto state = std::make_shared<RetryState>();
  auto encoder = remote_desktop::CreateDesktopH264Encoder(
      std::make_unique<RetryProbe>(state, true, stall),
      base::BindOnce(
          [](std::shared_ptr<RetryState> state) -> std::unique_ptr<Encoder> {
            EXPECT_EQ(state->primary_calls, 2);
            return std::make_unique<RetryProbe>(state, false, false);
          },
          state));
  for (int i = 1; i <= 3; ++i) {
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(320, 180));
    frame->SetFrameDataToBlack();
    frame->data()[0] = i;
    frame->mutable_updated_region()->SetRect(
        webrtc::DesktopRect::MakeXYWH(0, 0, 1, 1));
    Encoder::FrameParams params;
    params.key_frame = i == 1;
    params.fps = 30;
    params.duration = base::Hertz(30);
    params.bitrate_kbps = 1000;
    base::RunLoop loop;
    base::OneShotTimer deadline;
    deadline.Start(FROM_HERE, base::Seconds(8), loop.QuitClosure());
    encoder->Encode(
        std::move(frame), params,
        base::BindOnce(
            [](std::shared_ptr<RetryState> state, base::OnceClosure quit,
               Encoder::EncodeResult result,
               std::unique_ptr<Encoder::EncodedFrame> packet) {
              EXPECT_TRUE(result == Encoder::EncodeResult::SUCCEEDED);
              ASSERT_TRUE(packet && packet->key_frame && packet->data);
              EXPECT_EQ(packet->codec, webrtc::kVideoCodecH264);
              ++state->completions;
              if (state->completions == 3) {
                EXPECT_GT(packet->data->size(), 1u);
              }
              std::move(quit).Run();
            },
            state, loop.QuitClosure()));
    loop.Run();
    EXPECT_EQ(state->completions, i);
  }
  EXPECT_EQ(state->primary_calls, 2);
  EXPECT_EQ(state->secondary_calls, 2);
  if (stall) {
    std::printf(
        "PASS H264 timeout and late callback, native retry, "
        "software keyframe\n");
  } else {
    std::printf("PASS H264 encoder error, native retry, software keyframe\n");
  }
}

constexpr int kWidth = 1280, kHeight = 720;
class Encoded final : public webrtc::EncodedImageCallback {
 public:
  Result OnEncodedImage(const webrtc::EncodedImage& input,
                        const webrtc::CodecSpecificInfo* info) override {
    image = input;
    codec = info->codecType;
    quit.Run();
    return Result(Result::OK);
  }
  webrtc::EncodedImage image;
  webrtc::VideoCodecType codec = webrtc::kVideoCodecGeneric;
  base::RepeatingClosure quit;
};

class Pixels final : public webrtc::DecodedImageCallback {
 public:
  int32_t Decoded(webrtc::VideoFrame& frame) override {
    auto pixels = frame.video_frame_buffer()->ToI420();
    EXPECT_TRUE(pixels && pixels->width() == kWidth &&
                pixels->height() == kHeight);
    if (odd_capture) {
      // SAFETY: Both coordinates are within the checked decoded picture.
      EXPECT_GT(
          UNSAFE_BUFFERS(
              pixels->DataY()[(kHeight - 1) * pixels->StrideY() + kWidth - 1]),
          205);
    }
    if (check_rtp) {
      EXPECT_GT(frame.rtp_timestamp(), last_rtp);
      EXPECT_EQ(frame.rtp_timestamp() % 3000, 0u);
      last_rtp = frame.rtp_timestamp();
      const int offset = (kHeight / 4) * pixels->StrideU() + kWidth / 4;
      // SAFETY: the center lies within the chroma planes of this 1280x720
      // frame.
      int u = UNSAFE_BUFFERS(pixels->DataU()[offset]);
      int v = UNSAFE_BUFFERS(
          pixels->DataV()[(kHeight / 4) * pixels->StrideV() + kWidth / 4]);
      if ((last_rtp / 3000) % 2 == 0) {
        std::swap(u, v);
      }
      EXPECT_LT(u, 125);
      EXPECT_GT(v, 190);
    }
    CheckRow(pixels->DataY());
    return 0;
  }
  void CheckRow(const uint8_t* row) {
    // SAFETY: the checked output frame contains kWidth visible luma samples.
    int left = UNSAFE_BUFFERS(row[kWidth / 4]),
        right = UNSAFE_BUFFERS(row[3 * kWidth / 4]);
    if ((check_rtp ? last_rtp / 3000 - 1 : count) % 2) {
      std::swap(left, right);
    }
    std::printf("decoded=%d dark=%d light=%d\n", count + 1, left, right);
    EXPECT_LT(left, 45);
    EXPECT_GT(right, 210);
    ++count;
  }
  int count = 0;
  bool check_rtp = false;
  bool odd_capture = false;
  uint32_t last_rtp = 0;
};

void CheckCodec(remoting::protocol::WebrtcVideoEncoderFactory& factory,
                const webrtc::SdpVideoFormat& format,
                int frames,
                webrtc::VideoDecoderFactory* viewer = nullptr,
                std::optional<bool> expect_hardware = false,
                std::optional<unsigned> lose_after = {},
                bool odd_capture = false) {
  const bool av1 = format.name == "AV1";
  const auto codec = webrtc::PayloadStringToCodecType(format.name);
  EXPECT_TRUE(viewer || av1 || codec == webrtc::kVideoCodecH264);
  auto env = webrtc::CreateEnvironment();
  auto encoder = factory.Create(env, format);
  ASSERT_TRUE(encoder);
  webrtc::VideoCodec config;
  config.codecType = codec;
  config.width = kWidth - odd_capture;
  config.height = kHeight - odd_capture;
  config.maxFramerate = 30;
  config.numberOfSimulcastStreams = 1;
  if (codec == webrtc::kVideoCodecVP9) {
    config.VP9()->numberOfSpatialLayers = 1;
    config.VP9()->numberOfTemporalLayers = 1;
  }
  EXPECT_EQ(encoder->InitEncode(
                &config, {webrtc::VideoEncoder::Capabilities(false), 2, 1200}),
            0);
  webrtc::VideoEncoder::RateControlParameters rates;
  rates.bitrate.SetBitrate(0, 0, 3000000);
  rates.framerate_fps = 30;
  encoder->SetRates(rates);
  Encoded out;
  encoder->RegisterEncodeCompleteCallback(&out);
  Pixels pixels;
  pixels.odd_capture = odd_capture;
  std::unique_ptr<webrtc::VideoDecoder> decoder;
  ISVCDecoder* h264 = nullptr;
  if (viewer || av1) {
    pixels.check_rtp = viewer != nullptr;
    decoder = viewer ? viewer->Create(env, format)
                     : webrtc::CreateBuiltinVideoDecoderFactory()->Create(
                           env, format);
    webrtc::VideoDecoder::Settings settings;
    settings.set_codec_type(codec);
    settings.set_number_of_cores(2);
    EXPECT_TRUE(decoder && decoder->Configure(settings));
    decoder->RegisterDecodeCompleteCallback(&pixels);
  } else {
    EXPECT_EQ(WelsCreateDecoder(&h264), 0L);
    int decoder_threads = 0;
    EXPECT_EQ(h264->SetOption(DECODER_OPTION_NUM_OF_THREADS, &decoder_threads),
              0L);
    SDecodingParam settings{};
    settings.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    EXPECT_EQ(h264->Initialize(&settings), 0L);
  }
  auto check_h264_picture = [&](const SBufferInfo& image, const uint8_t* row) {
    if (!image.iBufferStatus) {
      return;
    }
    EXPECT_TRUE(row);
    EXPECT_EQ(image.UsrData.sSystemBuffer.iWidth, kWidth);
    EXPECT_EQ(image.UsrData.sSystemBuffer.iHeight, kHeight);
    EXPECT_EQ(image.uiOutYuvTimeStamp,
              static_cast<uint64_t>(pixels.count + 1) * 3000);
    pixels.CheckRow(row);
  };
  bool request_key = false;
  int hw = 0, sw = 0, lost = 0;
  bool saw_delta = false;
#if BUILDFLAG(IS_MAC)
  base::TimeTicks next_frame;
#endif
  for (int i = 0; i < frames; ++i) {
#if BUILDFLAG(IS_MAC)
    // The wrapper derives frame duration from wall time. Submitting the
    // next frame as soon as VT completes can exceed the negotiated 30 fps.
    if (!av1 && frames > 4) {
      const auto wait = next_frame - base::TimeTicks::Now();
      if (wait.is_positive()) {
        base::PlatformThread::Sleep(wait);
      }
      next_frame = base::TimeTicks::Now() + base::Hertz(30);
    }
#endif
    if (frames > 4 && i == frames / 2) {
      rates.bitrate.SetBitrate(0, 0, 1200000);
      encoder->SetRates(rates);
    }
    auto desktop = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(config.width, config.height));
    desktop->SetFrameDataToBlack();
    // Change a small patch so an ordinary desktop update can use prediction.
    constexpr int patch_width = 64;
    constexpr int patch_height = 32;
    const int center = i % 2 ? kWidth / 4 : 3 * kWidth / 4;
    std::vector<uint8_t> white(patch_width * patch_height * 4, 255);
    desktop->CopyPixelsFrom(
        white.data(), patch_width * 4,
        webrtc::DesktopRect::MakeXYWH(center - patch_width / 2, 0, patch_width,
                                      patch_height));
    if (odd_capture) {
      desktop->CopyPixelsFrom(
          white.data(), patch_width * 4,
          webrtc::DesktopRect::MakeXYWH(config.width - patch_width,
                                        config.height - patch_height,
                                        patch_width, patch_height));
    }
    if (viewer) {
      // Red and blue alternate at a separate sample point, independently of
      // luma.
      std::vector<uint32_t> patch(patch_width * patch_height,
                                  i % 2 ? 0xff0000ffu : 0xffff0000u);
      desktop->CopyPixelsFrom(
          reinterpret_cast<const uint8_t*>(patch.data()), patch_width * 4,
          webrtc::DesktopRect::MakeXYWH(kWidth / 2 - patch_width / 2,
                                        kHeight / 2 - patch_height / 2,
                                        patch_width, patch_height));
    }
    desktop->mutable_updated_region()->SetRect(
        webrtc::DesktopRect::MakeSize(desktop->size()));
    auto stats = std::make_unique<remoting::WebrtcVideoEncoder::FrameStats>();
    stats->screen_id = 1;
    auto frame = remoting::protocol::WebrtcVideoFrameAdapter::CreateVideoFrame(
        std::move(desktop), std::move(stats));
    frame.set_id(i);
    frame.set_rtp_timestamp((i + 1) * 3000);
    const bool key = i == 0 || i == frames / 2 || request_key;
    request_key = false;
    std::vector<webrtc::VideoFrameType> types{
        key ? webrtc::VideoFrameType::kVideoFrameKey
            : webrtc::VideoFrameType::kVideoFrameDelta};
    base::RunLoop loop;
    out.quit = loop.QuitClosure();
    base::OneShotTimer timeout;
    timeout.Start(FROM_HERE, base::Seconds(10), loop.QuitClosure());
    EXPECT_EQ(encoder->Encode(frame, &types), 0);
    loop.Run();
    std::printf("packet codec=%s rtp=%u bytes=%zu\n", format.name.c_str(),
                out.image.RtpTimestamp(), out.image.size());
    EXPECT_EQ(out.image.RtpTimestamp(), frame.rtp_timestamp());
    EXPECT_TRUE(out.codec == codec && out.image.size() &&
                (!key || out.image.FrameType() ==
                             webrtc::VideoFrameType::kVideoFrameKey));
    if (viewer) {
      if (av1) {
        remote_desktop::test::RoundTripAv1Payload(out.image);
#if BUILDFLAG(IS_MAC)
        if (key) {
          auto desc = remote_desktop::MacVTDecodeSession::Av1Format(out.image);
          EXPECT_TRUE(desc);
          const auto size = CMVideoFormatDescriptionGetDimensions(desc.get());
          EXPECT_EQ(size.width, kWidth);
          EXPECT_EQ(size.height, kHeight);
          EXPECT_EQ(CMFormatDescriptionGetMediaSubType(desc.get()),
                    kCMVideoCodecType_AV1);
        }
#endif
      }
      const int before = pixels.count;
      int result = decoder->Decode(out.image, 0);
      if (result < 0) {
        EXPECT_TRUE(expect_hardware.value_or(false) && lose_after &&
                    *lose_after == static_cast<unsigned>(i) &&
                    out.image.FrameType() ==
                        webrtc::VideoFrameType::kVideoFrameDelta);
        EXPECT_EQ(pixels.count, before);
        ++lost;
        request_key = true;
      } else {
        EXPECT_EQ(pixels.count, before + 1);
        EXPECT_EQ(pixels.last_rtp, frame.rtp_timestamp());
        const bool hardware = decoder->GetDecoderInfo().is_hardware_accelerated;
        if (expect_hardware.has_value()) {
          EXPECT_EQ(hardware, *expect_hardware &&
                                  (!lose_after ||
                                   static_cast<unsigned>(i) < *lose_after));
        }
        hardware ? ++hw : ++sw;
      }
    } else if (av1) {
      EXPECT_EQ(decoder->Decode(out.image, 0), 0);
    } else {
      SBufferInfo image{};
      image.uiInBsTimeStamp = out.image.RtpTimestamp();
      uint8_t* planes[3]{};
      auto status = h264->DecodeFrameNoDelay(out.image.data(), out.image.size(),
                                             planes, &image);
      EXPECT_TRUE(status == dsErrorFree);
      check_h264_picture(image, planes[0]);
    }
    saw_delta |=
        out.image.FrameType() == webrtc::VideoFrameType::kVideoFrameDelta;
    std::printf(
        "frame=%d size=%zu key=%d\n", i + 1, out.image.size(),
        out.image.FrameType() == webrtc::VideoFrameType::kVideoFrameKey);
  }
  // Main-profile streams may buffer pictures in display order. Signal end
  // of input once and verify every remaining picture before closing.
  if (h264) {
    int eos = 1;
    EXPECT_EQ(h264->SetOption(DECODER_OPTION_END_OF_STREAM, &eos), 0L);
    int remaining = 0;
    EXPECT_EQ(h264->GetOption(DECODER_OPTION_NUM_OF_FRAMES_REMAINING_IN_BUFFER,
                              &remaining),
              0L);
    EXPECT_GE(remaining, 0);
    EXPECT_LE(remaining, frames);
    for (int i = 0; i < remaining; ++i) {
      SBufferInfo image{};
      uint8_t* planes[3]{};
      EXPECT_TRUE(h264->FlushFrame(planes, &image) == dsErrorFree);
      check_h264_picture(image, planes[0]);
    }
  }
  EXPECT_EQ(pixels.count, frames - lost);
  if (viewer) {
    EXPECT_EQ(lost, expect_hardware.value_or(false) && lose_after &&
                            *lose_after != static_cast<unsigned>(frames / 2)
                        ? 1
                        : 0);
    std::printf(
        "VERIFIED codec=%s hardware=%d software=%d key_requests=%d pixels=%d "
        "last_rtp=%u\n",
        format.name.c_str(), hw, sw, lost, pixels.count, pixels.last_rtp);
  }
  EXPECT_TRUE(saw_delta);
  encoder->Release();
  if (decoder) {
    decoder->Release();
  }
  if (h264) {
    h264->Uninitialize();
    WelsDestroyDecoder(h264);
  }
  if (frames == 4) {
    std::printf("PASS %s four decoded frames\n", format.name.c_str());
  } else {
    std::printf("PASS %s %d decoded frames\n", format.name.c_str(),
                pixels.count);
  }
}
}  // namespace
TEST(DecoderFormatsTest, PreferVp9ProfileZeroRetainsFallbacks) {
  using namespace remote_desktop;
  using Format = webrtc::SdpVideoFormat;
  using Support = H264DecodeSupport;
  const auto vp9 = Format::VP9Profile0();
  const Format profile1("VP9", {{"profile-id", "1"}});
  const auto av1 = Format::AV1Profile0();
  const auto h264 = DesktopH264Format();
  const Format vp8("VP8");
  using Formats = std::vector<Format>;
  const Formats input{vp8, profile1, vp9, av1};
  for (auto support : {Support::kSoftware, Support::kHardware}) {
    auto order = [&](int choice) {
      return DesktopDecoderFormats(input, support, false, choice);
    };
    const auto automatic = order(prefs::kCodecAuto);
    EXPECT_EQ(automatic.front(), support == Support::kHardware ? h264 : av1);
    EXPECT_EQ(order(prefs::kPreferAV1).front(), av1);
    EXPECT_EQ(order(prefs::kPreferH264).front(), h264);
    const auto preferred = order(prefs::kPreferVP9);
    ASSERT_EQ(preferred.size(), automatic.size());
    EXPECT_EQ(preferred.front(), vp9);
    // Filtering out an unsupported format on the peer keeps the same order.
    auto without_vp9 = [&](Formats formats) {
      std::erase(formats, vp9);
      return formats;
    };
    EXPECT_EQ(without_vp9(preferred), without_vp9(automatic));
    EXPECT_EQ(DesktopDecoderFormats(without_vp9(input), support, false,
                                    prefs::kPreferVP9),
              without_vp9(automatic));
    EXPECT_EQ(DesktopDecoderFormats(input, support, true, prefs::kPreferVP9),
              Formats{h264});
  }
  EXPECT_TRUE(DesktopDecoderFormats(input, Support::kUnavailable, true,
                                    prefs::kPreferVP9).empty());
  EXPECT_EQ(DesktopDecoderFormats({vp8, profile1}, Support::kUnavailable,
                                  false, prefs::kPreferVP9),
            (Formats{vp8, profile1}));
}

TEST(HostCodecTest, FrameAndRecovery) {
  std::setbuf(stdout, nullptr);
  base::AtExitManager exit;
#if BUILDFLAG(IS_LINUX)
  remote_desktop::InitializeLinuxVea();
#endif
  base::SingleThreadTaskExecutor executor(base::MessagePumpType::DEFAULT);
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("HostCodecTest");
  {
#if BUILDFLAG(IS_MAC)
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-h264-stop-early")) {
      remote_desktop::test::CheckH264Stop(true, false, 4, 1000, false, nullptr,
                                          0, true);
    }
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-h264-stop-recheck")) {
      for (int bytes : {35000, 26000, 21000, 15000}) {
        remote_desktop::test::CheckH264Stop(true, false, 4, 1000, false,
                                            nullptr, bytes);
      }
    }
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-h264-stop-series")) {
      remote_desktop::test::CheckH264StopSeries();
    }
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-h264-stop-jitter")) {
      using remote_desktop::test::CheckH264StopSeries;
      using remote_desktop::test::StopCadence;
      CheckH264StopSeries(StopCadence::kSparse);
      CheckH264StopSeries(StopCadence::kNextFrame);
    }
    const bool probe_tail = base::CommandLine::ForCurrentProcess()->HasSwitch(
        "check-h264-stop-tail");
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-h264-stop-origin")) {
      for (int quarters : {4, 2}) {
        remote_desktop::test::CheckH264Stop(false, false, quarters, 354, true);
        remote_desktop::test::CheckH264Stop(true, false, quarters, 354, true);
      }
    }
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-h264-stop-rates")) {
      for (int kbps : {486, 600, 1000}) {
        remote_desktop::test::CheckH264Stop(true, false, 4, kbps);
      }
    }
    const bool probe_areas = base::CommandLine::ForCurrentProcess()->HasSwitch(
        "check-h264-stop-areas");
    if (probe_tail || probe_areas ||
        base::CommandLine::ForCurrentProcess()->HasSwitch("check-h264-stop")) {
      for (int quarters : {4, 2, 1}) {
        remote_desktop::test::CheckH264Stop(false, probe_tail, quarters);
        remote_desktop::test::CheckH264Stop(true, probe_tail, quarters);
        if (!probe_areas) {
          break;
        }
      }
    }
#endif
    if (base::CommandLine::ForCurrentProcess()->HasSwitch("check-vea-rates")) {
      remote_desktop::test::CheckVeaRates();
    }
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "check-encoder-retry")) {
      CheckKeyDrops(false);
      CheckKeyDrops(true);
      CheckEncoderRetry(false);
      CheckEncoderRetry(true);
    }
    remoting::protocol::WebrtcVideoEncoderFactory factory;
    auto formats = factory.GetSupportedFormats();
    ASSERT_TRUE(formats.size() >= 2 && formats[0].name == "AV1" &&
                formats[1].name == "H264");
    const int frames =
        base::CommandLine::ForCurrentProcess()->HasSwitch("continuous") ? 90
                                                                        : 4;
#if BUILDFLAG(IS_MAC)
    auto create = remote_desktop::WithMacVideoDecoders;
#else
    auto create = remote_desktop::WithLinuxVideoDecoders;
#endif
    if (base::CommandLine::ForCurrentProcess()->HasSwitch("check-vpx")) {
      auto viewer = create(webrtc::CreateBuiltinVideoDecoderFactory(), {});
      const auto supported = viewer->GetSupportedFormats();
      for (const char* name : {"VP8", "VP9"}) {
        const webrtc::SdpVideoFormat format(name);
        EXPECT_TRUE(format.IsCodecInList(formats));
        EXPECT_TRUE(format.IsCodecInList(supported));
        // VP8 remains software-only. VP9 independently selects hardware
        // at each end. The acceleration suite can require either direction.
        CheckCodec(factory, format, frames, viewer.get(),
                   format.name == "VP9" ? std::nullopt : std::optional(false));
      }
    } else if (base::CommandLine::ForCurrentProcess()->HasSwitch(
                   "viewer-decoder")) {
      // The Linux VA encoder inserts an IDR at frame 31. Pick frame 30
      // for the delta-loss case so it really exercises a keyframe request.
#if BUILDFLAG(IS_LINUX)
      CheckVaOutputSlot();
      constexpr unsigned before_delta = 29;
#else
      CheckPixelAperture();
      constexpr unsigned before_delta = 30;
#endif
      for (auto fault : {std::optional<unsigned>{}, std::optional<unsigned>{0},
                         std::optional<unsigned>{before_delta},
                         std::optional<unsigned>{45}}) {
        auto viewer = create(webrtc::CreateBuiltinVideoDecoderFactory(), fault);
        const auto supported = viewer->GetSupportedFormats();
#if BUILDFLAG(IS_MAC)
        if (base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
                "viewer-video-codec") == "h264") {
          ASSERT_EQ(supported.size(), 1u);
          EXPECT_TRUE(formats[1].IsSameCodec(supported.front()));
          EXPECT_TRUE(!viewer->Create(webrtc::CreateEnvironment(), formats[0]));
          CheckCodec(factory, formats[1], 90, viewer.get(),
                     VTIsHardwareDecodeSupported(kCMVideoCodecType_H264));
          break;
        }
#endif
        EXPECT_TRUE(formats[0].IsCodecInList(supported));
#if BUILDFLAG(IS_LINUX)
        if (base::CommandLine::ForCurrentProcess()->HasSwitch(
                "expect-no-h264")) {
          EXPECT_TRUE(!formats[1].IsCodecInList(supported));
          CheckCodec(factory, formats[0], 90, viewer.get());
          break;
        }
#endif
#if BUILDFLAG(IS_MAC)
        const bool prefer_h264 =
            VTIsHardwareDecodeSupported(kCMVideoCodecType_H264);
#else
        const bool prefer_h264 =
            base::CommandLine::ForCurrentProcess()->HasSwitch(
                "expect-h264-hardware");
#endif
        ASSERT_TRUE(supported.size() >= 2);
        EXPECT_TRUE(
            formats[prefer_h264 ? 1 : 0].IsSameCodec(supported.front()));
        EXPECT_TRUE(formats[prefer_h264 ? 0 : 1].IsSameCodec(supported[1]));
        for (size_t idx : {0u, 1u}) {
#if BUILDFLAG(IS_MAC)
          bool hw = VTIsHardwareDecodeSupported(
              idx == 0 ? kCMVideoCodecType_AV1 : kCMVideoCodecType_H264);
#else
          bool hw = base::CommandLine::ForCurrentProcess()->HasSwitch(
              idx == 0 ? "expect-av1-hardware" : "expect-h264-hardware");
#endif
          std::printf("TEST %s hardware_expected=%d fault_after=%d\n",
                      formats[idx].name.c_str(), hw,
                      fault ? static_cast<int>(*fault) : -1);
#if BUILDFLAG(IS_LINUX)
          if (idx == 1 && !fault && hw &&
              base::CommandLine::ForCurrentProcess()->HasSwitch(
                  "test-odd-va-capture")) {
            CheckCodec(factory, formats[idx], 4, viewer.get(), true, {}, true);
          }
#endif
          CheckCodec(factory, formats[idx], 90, viewer.get(), hw && fault != 0,
                     fault);
        }
      }
    } else {
      CheckCodec(factory, formats[0], frames);
      CheckCodec(factory, formats[1], frames);
    }
    base::RunLoop().RunUntilIdle();
  }
  base::ThreadPoolInstance::Get()->Shutdown();
  return;
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  const int result = RUN_ALL_TESTS();
  return result == 0 && testing::UnitTest::GetInstance()->skipped_test_count()
             ? 2
             : result;
}
