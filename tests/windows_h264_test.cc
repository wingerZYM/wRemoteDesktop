// Exercises the Windows Host encoder and the decoder actually advertised by
// Viewer.
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/process/process_metrics.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/threading/platform_thread.h"
#include "media/base/win/mf_initializer.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/host/win/h264/rate_control.h"
#include "remote_desktop/tests/av1_rtp.h"
#include "remote_desktop/tests/vea_rate_check.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "remote_desktop/viewer/win/d2d_renderer.h"
#include "remote_desktop/viewer/win/h264/decoder.h"
#include "remote_desktop/viewer/win/h264/native_frame.h"
#include "remoting/codec/webrtc_video_encoder_av1.h"
#include "remoting/protocol/webrtc_video_encoder_factory.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/libyuv/include/libyuv/convert_argb.h"
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/video_codecs/builtin_video_decoder_factory.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"
// The RTP implementations are linked through webrtc_component, which is
// the Chromium-supported dependency for non-WebRTC targets. Its public
// headers omit these concrete packetizers used by this round-trip test.
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"

namespace remote_desktop {
// An occluded DXGI window can finish a draw without presenting it. Read two
// pixels from its actual render target to validate the moving image in that
// case.
class D2dRendererTestApi {
 public:
  bool CheckOccludedFrame(D2dRenderer& renderer, int white, int black) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(renderer.swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back)))) {
      return false;
    }
    // A fallback from native NV12 to Direct2D changes the swap chain's
    // device. Read the new back buffer with its own immediate context.
    ComPtr<ID3D11Device> device, previous;
    back->GetDevice(&device);
    if (staging_) {
      staging_->GetDevice(&previous);
    }
    if (device.Get() != previous.Get()) {
      staging_.Reset();
      device->GetImmediateContext(context_.ReleaseAndGetAddressOf());
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = 2;
      desc.Height = desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging_))) {
        return false;
      }
    }
    UINT index = 0;
    for (UINT x : {static_cast<UINT>(white), static_cast<UINT>(black)}) {
      D3D11_BOX pixel{x, 10, 0, x + 1, 11, 1};
      context_->CopySubresourceRegion(staging_.Get(), 0, index++, 0, 0,
                                      back.Get(), 0, &pixel);
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      return false;
    }
    // SAFETY: This staging row contains two four-byte BGRA pixels.
    auto pixels = UNSAFE_BUFFERS(
        base::span(static_cast<const uint8_t*>(mapped.pData), 8u));
    const bool matched = pixels[0] > 210 && pixels[4] < 40;
    context_->Unmap(staging_.Get(), 0);
    return matched;
  }

 private:
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
};
}  // namespace remote_desktop

namespace {
using Encoder = remoting::WebrtcVideoEncoder;

std::unique_ptr<Encoder::EncodedFrame> Encode(
    Encoder& encoder,
    std::unique_ptr<webrtc::DesktopFrame> frame,
    bool key,
    int kbps,
    int fps = 30,
    bool allow_frame_skip = false) {
  frame->mutable_updated_region()->SetRect(
      webrtc::DesktopRect::MakeSize(frame->size()));
  Encoder::FrameParams params;
  params.key_frame = key;
  params.fps = fps;
  params.duration = base::Hertz(fps);
  params.bitrate_kbps = kbps;
  std::unique_ptr<Encoder::EncodedFrame> packet;
  base::RunLoop loop;
  encoder.Encode(
      std::move(frame), params,
      base::BindOnce(
          [](base::RunLoop* loop, std::unique_ptr<Encoder::EncodedFrame>* out,
             Encoder::EncodeResult result,
             std::unique_ptr<Encoder::EncodedFrame> frame) {
            EXPECT_TRUE(result == Encoder::EncodeResult::SUCCEEDED);
            *out = std::move(frame);
            loop->Quit();
          },
          &loop, &packet));
  loop.Run();
  if (packet) {
    EXPECT_TRUE(packet->data && packet->data->size());
  } else {
    EXPECT_TRUE(allow_frame_skip);
  }
  return packet;
}

enum class Failure { kNone, kError, kStall };
class FailAfterFirstFrame final : public Encoder {
 public:
  FailAfterFirstFrame(Failure failure,
                      int& calls,
                      std::unique_ptr<Encoder> first)
      : failure_(failure), calls_(calls), hardware_(std::move(first)) {}
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    if (++calls_ == 1 || failure_ == Failure::kNone) {
      // Require a real upstream result before the wrapper has a chance to fall
      // back.
      hardware_->Encode(std::move(frame), params,
                        base::BindOnce(
                            [](EncodeCallback done, EncodeResult status,
                               std::unique_ptr<EncodedFrame> packet) {
                              EXPECT_TRUE(status == EncodeResult::SUCCEEDED &&
                                          packet && packet->data &&
                                          packet->data->size());
                              std::move(done).Run(status, std::move(packet));
                            },
                            std::move(done)));
      return;
    }
    if (failure_ == Failure::kError) {
      std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
    }
  }

 private:
  Failure failure_;
  int& calls_;
  std::unique_ptr<Encoder> hardware_;
};

// Reproduce desktop rate changes after bandwidth probing on a fast link,
// including the low capture cadence that amplifies the Intel MFT's CBR update.
bool CheckHardwareRateChanges(bool driver_control) {
  constexpr int width = 1920, height = 1080, frames = 96;
  auto gpu = remote_desktop::CreateVeaEncoder(webrtc::kVideoCodecH264,
                                              {width, height}, 30);
  if (!gpu) {
    return false;
  }
  int calls = 0;
  if (!driver_control) {
    gpu = std::make_unique<FailAfterFirstFrame>(Failure::kNone, calls,
                                                std::move(gpu));
  }
  auto encoder = remote_desktop::CreateDesktopH264Encoder(std::move(gpu));
  constexpr std::array rates = {10500, 20000, 40000, 60000,
                                4000,  20000, 60000, 8000};
  constexpr std::array cadences = {30, 32, 19, 30, 20, 28};
  int emitted = 0;
  int last_output = -1;
  for (int i = 0; i < frames; ++i) {
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(width, height));
    // Create a changing, reproducible texture to exercise both the rate
    // controller and the encoder on exactly the same inputs in both builds.
    for (int y = 0; y < height; ++y) {
      // SAFETY: Each allocated BGRA scanline fits width uint32_t pixels.
      auto row = UNSAFE_BUFFERS(base::span(
          reinterpret_cast<uint32_t*>(frame->GetFrameDataAtPos({0, y})),
          static_cast<size_t>(width)));
      for (int x = 0; x < width; ++x) {
        const uint32_t v = ((x + i * 5) ^ (y * 3)) & 255;
        row[x] = 0xff000000u | (v * 0x010101u);
      }
    }
    auto packet = Encode(*encoder, std::move(frame), i == 0, rates[i / 12],
                         cadences[i % 6], driver_control);
    if (!driver_control && calls != i + 1) {
      return false;
    }
    if (packet) {
      EXPECT_EQ(packet->codec, webrtc::kVideoCodecH264);
      ++emitted;
      last_output = i;
    }
  }
  // OpenH264 may skip individual frames after a sudden bandwidth reduction.
  if (emitted < frames / 2 || last_output < frames - 4) {
    return false;
  }
  std::cout << "PASS H264 variable bitrate/cadence frames=" << frames
            << " packets=" << emitted << std::endl;
  return true;
}

class Output final : public webrtc::DecodedImageCallback {
 public:
  int32_t Decoded(webrtc::VideoFrame& frame) override {
    auto pixels = frame.video_frame_buffer()->ToI420();
    EXPECT_TRUE(pixels && pixels->width() == 1280 && pixels->height() == 720);
    // Both sampled pixels are inside the first allocated luma row.
    EXPECT_LT(*pixels->DataY(), 40);
    EXPECT_GT(UNSAFE_BUFFERS(pixels->DataY()[960]), 212);
    EXPECT_EQ(frame.rtp_timestamp(), count * 3000u);
    ++count;
    return 0;
  }
  int count = 0;
};

void RoundTrip(webrtc::VideoDecoderFactory& factory,
               webrtc::VideoCodecType codec,
               Failure failure,
               std::unique_ptr<Encoder> first = nullptr) {
  int calls = 0;
  const bool check_calls = !!first;
  if (first) {
    first =
        std::make_unique<FailAfterFirstFrame>(failure, calls, std::move(first));
  }
  const bool av1 = codec == webrtc::kVideoCodecAV1;
  auto encoder =
      av1 ? remote_desktop::CreateDesktopAv1Encoder(
                std::make_unique<remoting::WebrtcVideoEncoderAV1>(),
                std::move(first))
          : remote_desktop::CreateDesktopH264Encoder(std::move(first));
  auto formats = factory.GetSupportedFormats();
  auto format = std::ranges::find_if(formats, [av1](const auto& f) {
    return av1 ? f.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0())
               : f.name == "H264";
  });
  EXPECT_TRUE(format != formats.end());
  auto decoder = factory.Create(webrtc::CreateEnvironment(), *format);
  webrtc::VideoDecoder::Settings settings;
  settings.set_number_of_cores(2);
  settings.set_codec_type(codec);
  EXPECT_TRUE(decoder && decoder->Configure(settings));
  Output output;
  decoder->RegisterDecodeCompleteCallback(&output);
  for (int i = 0; i < 4; ++i) {
    // Test odd input dimensions after switching to the software encoder.
    const bool odd = !av1 && failure != Failure::kNone && i == 3;
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(1280 - odd, 720 - odd));
    for (int y = 0; y < frame->size().height(); ++y) {
      // SAFETY: Each BGRA row includes width * 4 initialized/allocated bytes.
      auto row = UNSAFE_BUFFERS(
          base::span(frame->GetFrameDataAtPos({0, y}),
                     static_cast<size_t>(frame->size().width()) * 4));
      std::ranges::fill(row.first(640u * 4), 0);
      std::ranges::fill(row.subspan(640u * 4), 255);
    }
    auto packet = Encode(*encoder, std::move(frame), i == 0, 3000);
    EXPECT_TRUE(packet->codec == codec);
    if (!i || (i == 1 && failure != Failure::kNone)) {
      EXPECT_TRUE(packet->key_frame);
    }
    webrtc::EncodedImage image;
    image.SetEncodedData(packet->data);
    image.SetRtpTimestamp(i * 3000u);
    image.SetFrameType(packet->key_frame
                           ? webrtc::VideoFrameType::kVideoFrameKey
                           : webrtc::VideoFrameType::kVideoFrameDelta);
    EXPECT_EQ(decoder->Decode(image, 0), 0);
    EXPECT_EQ(output.count, i + 1);
  }
  if (check_calls) {
    EXPECT_EQ(calls, failure == Failure::kNone ? 4 : 2);
  }
  decoder->Release();
}

void CheckDecoderFormatOrder() {
  using remote_desktop::DesktopDecoderFormats;
  using remote_desktop::H264DecodeSupport;
  const auto h264 = remote_desktop::DesktopH264Format();
  const auto av1 = webrtc::SdpVideoFormat::AV1Profile0();
  const auto vp8 = webrtc::SdpVideoFormat::VP8();
  const std::vector<webrtc::SdpVideoFormat> builtin = {vp8, h264, av1};
  EXPECT_TRUE(DesktopDecoderFormats(builtin, H264DecodeSupport::kHardware,
                                    false) == (std::vector{h264, av1, vp8}));
  EXPECT_TRUE(DesktopDecoderFormats(builtin, H264DecodeSupport::kSoftware,
                                    false) == (std::vector{av1, h264, vp8}));
  EXPECT_TRUE(DesktopDecoderFormats(builtin, H264DecodeSupport::kUnavailable,
                                    false) == (std::vector{av1, vp8}));
  EXPECT_TRUE(DesktopDecoderFormats({vp8}, H264DecodeSupport::kSoftware,
                                    false) == (std::vector{h264, vp8}));
  EXPECT_TRUE(DesktopDecoderFormats(builtin, H264DecodeSupport::kSoftware,
                                    true) == (std::vector{h264}));
  EXPECT_TRUE(
      DesktopDecoderFormats(builtin, H264DecodeSupport::kUnavailable, true)
          .empty());
}

void CheckFormats(const webrtc::VideoDecoderFactory& viewer) {
  auto host =
      remoting::protocol::WebrtcVideoEncoderFactory().GetSupportedFormats();
  auto legacy =
      webrtc::CreateBuiltinVideoDecoderFactory()->GetSupportedFormats();
  auto current = viewer.GetSupportedFormats();
  EXPECT_EQ(host.front().name, "AV1");
  EXPECT_EQ(host.at(1).name, "H264");
  EXPECT_TRUE(host.front().IsCodecInList(current));
  EXPECT_TRUE(!host.at(1).IsCodecInList(legacy));
  for (const char* name : {"AV1", "VP9", "VP8"}) {
    webrtc::SdpVideoFormat codec(name);
    EXPECT_TRUE(codec.IsCodecInList(legacy) && codec.IsCodecInList(current) &&
                codec.IsCodecInList(host));
  }
}

// Optional encoder-only comparison. Use the same 3360x2100 BGRA image for both
// codecs.
void Benchmark(Encoder& encoder,
               const char* name,
               base::span<const uint8_t> source) {
  constexpr int width = 1920, height = 1080, warmup = 12, samples = 90;
  EXPECT_EQ(source.size(), 3360u * 2100 * 4);
  auto metrics = base::ProcessMetrics::CreateCurrentProcessMetrics();
  base::TimeDelta elapsed, cpu;
  size_t bytes = 0;
  const auto start_time = base::TimeTicks::Now();
  for (int i = 0; i < warmup + samples; ++i) {
    const auto wait = start_time + i * base::Hertz(30) - base::TimeTicks::Now();
    if (wait.is_positive()) {
      base::PlatformThread::Sleep(wait);
    }
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(width, height));
    for (int y = 0; y < height; ++y) {
      auto row = source.subspan(
          static_cast<size_t>((y + 8 * i) % 2100) * 3360 * 4, width * 4u);
      // SAFETY: the allocated width-pixel BGRA destination row holds row.size()
      // bytes.
      UNSAFE_BUFFERS(base::span(frame->GetFrameDataAtPos({0, y}), row.size()))
          .copy_from(row);
    }
    const auto cpu_start = metrics->GetCumulativeCPUUsage().value();
    const auto start = base::TimeTicks::Now();
    auto packet = Encode(encoder, std::move(frame), i == 0, 6000);
    if (i >= warmup) {
      elapsed += base::TimeTicks::Now() - start;
      cpu += metrics->GetCumulativeCPUUsage().value() - cpu_start;
      bytes += packet->data->size();
    }
  }
  std::cout << std::fixed << std::setprecision(2) << name << ' ' << samples
            << " frames elapsed_ms/frame="
            << elapsed.InMillisecondsF() / samples
            << " cpu_ms/frame=" << cpu.InMillisecondsF() / samples
            << " encoded_bytes=" << bytes << std::endl;
}

// Verify moving pixels, RTP order and which backend actually delivered them.
// Exercise a real 32-bit timestamp wrap during every 90-frame run.
constexpr uint32_t kStartRtp = UINT32_MAX - 15u * 3000;

class MovingOutput final : public webrtc::DecodedImageCallback {
 public:
  MovingOutput()
      : window_(
            CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                            L"STATIC",
                            L"wRD Viewer codec test",
                            WS_POPUP | WS_VISIBLE,
                            10,
                            10,
                            640,
                            360,
                            nullptr,
                            nullptr,
                            GetModuleHandleW(nullptr),
                            nullptr)),
        bgra_(1280 * 720 * 4) {
    EXPECT_TRUE(window_);
    UpdateWindow(window_);
  }
  ~MovingOutput() override { DestroyWindow(window_); }

  int32_t Decoded(webrtc::VideoFrame& frame) override {
    const uint32_t id = (frame.rtp_timestamp() - kStartRtp) / 3000;
    EXPECT_EQ(frame.rtp_timestamp(), kStartRtp + id * 3000);
    EXPECT_EQ(id, expected);
    auto pixels = frame.video_frame_buffer()->ToI420();
    EXPECT_TRUE(pixels && pixels->width() == 1280 && pixels->height() == 720);
    const int x = 64 + (id % 12) * 80;
    // SAFETY: The checked pixels are within the 1280-wide first luma row.
    EXPECT_GT(UNSAFE_BUFFERS(pixels->DataY()[x + 16]), 212);
    EXPECT_LT(UNSAFE_BUFFERS(pixels->DataY()[64 + ((id + 1) % 12) * 80 + 16]),
              40);
    EXPECT_EQ(libyuv::I420ToARGB(pixels->DataY(), pixels->StrideY(),
                                 pixels->DataU(), pixels->StrideU(),
                                 pixels->DataV(), pixels->StrideV(),
                                 bgra_.data(), 1280 * 4, 1280, 720),
              0);
    RECT dest{};
    EXPECT_TRUE(GetClientRect(window_, &dest));
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    auto native =
        remote_desktop::NativeFrame::Wrap(*frame.video_frame_buffer());
    HRESULT hr;
    if (native) {
      EXPECT_EQ(remote_desktop::NativeFrame::From(native.get()), native.get());
      hr = renderer_.PaintNv12(window_, dest, native->texture(), 1280, 720);
      ++native_count;
      if (id == 89) {
        auto cpu = native->Fallback();
        EXPECT_TRUE(cpu && cpu->data() &&
                    !remote_desktop::NativeFrame::From(cpu.get()));
        EXPECT_GT(*cpu->GetFrameDataAtPos({x + 16, 10}), 210);
      }
    } else {
      hr = renderer_.Paint(window_, dest, bgra_.data(), 1280, 720, 1280 * 4,
                           count + 1);
    }
    EXPECT_TRUE(hr == S_OK || hr == DXGI_STATUS_OCCLUDED);
    if (hr == S_OK) {
      ++presented;
    } else {
      const int white = (x + 16) * dest.right / 1280;
      const int black = (64 + ((id + 1) % 12) * 80 + 16) * dest.right / 1280;
      EXPECT_TRUE(readback_.CheckOccludedFrame(renderer_, white, black));
    }
    ++count;
    return 0;
  }
  unsigned native_count = 0;
  int presented = 0;
  uint32_t expected = 0;
  int count = 0;

 private:
  const HWND window_;
  std::vector<uint8_t> bgra_;
  remote_desktop::D2dRenderer renderer_;
  remote_desktop::D2dRendererTestApi readback_;
};

void CheckViewerHardware(bool av1, uint32_t lose_after) {
  auto factory = remote_desktop::WithWindowsVideoDecoders(
      webrtc::CreateBuiltinVideoDecoderFactory(), lose_after);
  const auto formats = factory->GetSupportedFormats();
  auto format = std::ranges::find_if(formats, [av1](const auto& f) {
    return av1 ? f.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0())
               : f.name == "H264";
  });
  EXPECT_TRUE(format != formats.end());
  auto decoder = factory->Create(webrtc::CreateEnvironment(), *format);
  webrtc::VideoDecoder::Settings settings;
  settings.set_number_of_cores(2);
  settings.set_codec_type(av1 ? webrtc::kVideoCodecAV1
                              : webrtc::kVideoCodecH264);
  EXPECT_TRUE(decoder && decoder->Configure(settings));
  MovingOutput out;
  decoder->RegisterDecodeCompleteCallback(&out);
  auto encoder = av1 ? remote_desktop::CreateDesktopAv1Encoder(
                           std::make_unique<remoting::WebrtcVideoEncoderAV1>())
                     : remote_desktop::CreateDesktopH264Encoder();
  bool request_key = true;
  unsigned requests = 0;
  for (unsigned i = 0; i < 90; ++i) {
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
        webrtc::DesktopSize(1280, 720));
    frame->SetFrameDataToBlack();
    int x = 64 + (i % 12) * 80;
    for (int y = 0; y < 80; ++y) {
      // SAFETY: The 64-pixel marker fits entirely inside this row.
      auto block =
          UNSAFE_BUFFERS(base::span(frame->GetFrameDataAtPos({x, y}), 64u * 4));
      std::ranges::fill(block, 255);
    }
    auto packet = Encode(*encoder, std::move(frame), request_key, 3000);
    if (request_key) {
      EXPECT_TRUE(packet->key_frame);
    }
    request_key = false;
    webrtc::EncodedImage image;
    image.SetEncodedData(packet->data);
    image.SetRtpTimestamp(kStartRtp + i * 3000);
    image._encodedWidth = 1280;
    image._encodedHeight = 720;
    image.SetFrameType(packet->key_frame
                           ? webrtc::VideoFrameType::kVideoFrameKey
                           : webrtc::VideoFrameType::kVideoFrameDelta);
    if (av1) {
      remote_desktop::test::RoundTripAv1Payload(image);
    }
    out.expected = i;
    const int before = out.count;
    int32_t result = decoder->Decode(image, 0);
    if (lose_after && i == lose_after) {
      EXPECT_TRUE(!packet->key_frame);
      EXPECT_EQ(result, WEBRTC_VIDEO_CODEC_ERROR);
      EXPECT_EQ(out.count, before);
      ++requests;
      request_key = true;
      continue;
    }
    EXPECT_EQ(result, WEBRTC_VIDEO_CODEC_OK);
    EXPECT_EQ(out.count, before + 1);
    EXPECT_EQ(decoder->GetDecoderInfo().is_hardware_accelerated,
              !lose_after || i < lose_after);
  }
  EXPECT_EQ(requests, lose_after ? 1u : 0u);
  const auto renderer =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "viewer-renderer");
  const bool readback = renderer == "gdi" || renderer == "d2d";
  EXPECT_EQ(out.native_count, readback ? 0u : (lose_after ? lose_after : 90u));
  std::cout << "PASS " << (av1 ? "AV1" : "H264")
            << " hardware=" << (lose_after ? lose_after : 90)
            << " software=" << (lose_after ? 89 - lose_after : 0)
            << " keyframe_requests=" << requests
            << " verified_and_drawn=" << out.count
            << " native=" << out.native_count << " presented=" << out.presented
            << std::endl;
  decoder->Release();
}

void RunTests() {
  auto factory = remote_desktop::WithWindowsVideoDecoders(
      webrtc::CreateBuiltinVideoDecoderFactory());
  CheckDecoderFormatOrder();
  CheckFormats(*factory);
  std::puts(
      "PASS negotiated formats with current and legacy Windows Viewer "
      "factories");
  auto hardware = [](webrtc::VideoCodecType codec) {
    return remote_desktop::CreateVeaEncoder(codec, {1280, 720}, 30);
  };
  RoundTrip(*factory, webrtc::kVideoCodecAV1, Failure::kNone);
  std::puts("PASS AV1 automatic selection and four decoded frames");
  std::puts("TEST AV1 injected failures (libaom stand-in for the GPU)");
  for (auto failure : {Failure::kError, Failure::kStall}) {
    RoundTrip(*factory, webrtc::kVideoCodecAV1, failure,
              std::make_unique<remoting::WebrtcVideoEncoderAV1>());
  }
  std::puts(
      "PASS AV1 simulated encoder error and timeout, same Viewer decoder");
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          "require-av1-hardware")) {
    for (auto failure : {Failure::kNone, Failure::kError, Failure::kStall}) {
      auto gpu = hardware(webrtc::kVideoCodecAV1);
      EXPECT_TRUE(gpu) << "No compatible AV1 hardware profile";
      RoundTrip(*factory, webrtc::kVideoCodecAV1, failure, std::move(gpu));
    }
    std::puts("PASS strict AV1 GPU first frame and midstream fallback");
  }
  if (hardware(webrtc::kVideoCodecH264)) {
    for (auto failure : {Failure::kNone, Failure::kError, Failure::kStall}) {
      RoundTrip(*factory, webrtc::kVideoCodecH264, failure,
                hardware(webrtc::kVideoCodecH264));
    }
    std::puts(
        "PASS H264 hardware, error and timeout, four decoded frames each");
  }
  auto path = base::CommandLine::ForCurrentProcess()->GetSwitchValuePath(
      "benchmark-frame");
  if (!path.empty()) {
    std::string pixels;
    EXPECT_TRUE(
        base::ReadFileToStringWithMaxSize(path, &pixels, 3360u * 2100 * 4));
    auto gpu = remote_desktop::CreateVeaEncoder(webrtc::kVideoCodecH264,
                                                {1920, 1080}, 30);
    EXPECT_TRUE(gpu);
    remoting::WebrtcVideoEncoderAV1 av1;
    Benchmark(*gpu, "hardware-H264", base::as_byte_span(pixels));
    Benchmark(av1, "software-AV1", base::as_byte_span(pixels));
  }
}
}  // namespace


TEST(WindowsCodecTest, FallbackAndRateControl) {
  std::setbuf(stdout, nullptr);
  base::AtExitManager exit;
  const bool driver_control = base::CommandLine::ForCurrentProcess()->HasSwitch(
      "exercise-h264-driver-rate-control");
  if (driver_control) {
    base::FeatureList::InitInstance("",
                                    "MediaFoundationUseSWBRCForH264Desktop");
  } else {
    remote_desktop::InitializeWindowsDesktopRateControl();
  }
  base::SingleThreadTaskExecutor executor(base::MessagePumpType::IO);
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("CodecTest");
  const bool require_hardware =
      base::CommandLine::ForCurrentProcess()->HasSwitch("require-av1-hardware");
  int result = 0;
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("check-vea-rates")) {
    remote_desktop::test::CheckVeaRates();
  } else if (driver_control ||
             base::CommandLine::ForCurrentProcess()->HasSwitch(
                 "require-h264-rate-changes")) {
    result = CheckHardwareRateChanges(driver_control) ? 0 : 1;
  } else if (require_hardware && !remote_desktop::CreateVeaEncoder(
                                     webrtc::kVideoCodecAV1, {1280, 720}, 30)) {
    std::puts("No compatible AV1 hardware profile (1280x720 at 30 fps)");
    result = 2;
  } else {
    if (base::CommandLine::ForCurrentProcess()->HasSwitch(
            "require-viewer-hardware")) {
      for (bool av1 : {true, false}) {
        CheckViewerHardware(av1, 0);
        CheckViewerHardware(av1, 30);
      }
    } else {
      RunTests();
    }
  }
  base::ThreadPoolInstance::Get()->Shutdown();
  if (result == 2) {
    GTEST_SKIP() << "AV1 hardware unavailable";
  }
  EXPECT_EQ(result, 0);
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  const int result = RUN_ALL_TESTS();
  return result == 0 && testing::UnitTest::GetInstance()->skipped_test_count()
             ? 2
             : result;
}
