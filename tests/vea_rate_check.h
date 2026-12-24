#pragma once

#include <cstdio>
#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/video_rate.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

namespace remote_desktop::test {
// Direct VEA exercises the real driver. A software fallback cannot pass.
inline void CheckVeaRates() {
  using Encoder = remoting::WebrtcVideoEncoder;
  diagnostics::Begin(true);
  auto encoder = CreateVeaEncoder(webrtc::kVideoCodecH264, {1920, 1080}, 30);
  if (!encoder) {
    GTEST_SKIP() << "No H.264 VEA encoder for 1920x1080 at 30 fps";
  }
  base::ScopedClosureRunner restore(
      base::BindOnce([](int limit) { host_video_limit_bps.store(limit); },
                     host_video_limit_bps.load()));
  for (int i = 0; i < 76; ++i) {
    SCOPED_TRACE(i);
    const bool resize = i == 75;
    const int target = i == 0 ? 3000 : i == 73 ? 4125 : 5500;
    host_video_limit_bps.store(i == 74 ? 300000 : kMaxVideoBps);
    auto size = resize ? webrtc::DesktopSize(1280, 720)
                       : webrtc::DesktopSize(1920, 1080);
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(size);
    frame->SetFrameDataToBlack();
    frame->data()[0] = i;
    frame->mutable_updated_region()->SetRect(
        webrtc::DesktopRect::MakeSize(size));
    Encoder::FrameParams params;
    params.fps = 30;
    params.duration = base::Hertz(30);
    params.bitrate_kbps = target;
    params.key_frame = i == 0;
    base::RunLoop loop;
    base::OneShotTimer deadline;
    deadline.Start(FROM_HERE, base::Seconds(8), loop.QuitClosure());
    struct Response {
      std::optional<Encoder::EncodeResult> result;
      bool key = false;
      size_t bytes = 0;
    };
    auto output = std::make_shared<Response>();
    encoder->Encode(std::move(frame), params,
                    base::BindOnce(
                        [](std::shared_ptr<Response> out,
                           base::OnceClosure quit, Encoder::EncodeResult result,
                           std::unique_ptr<Encoder::EncodedFrame> packet) {
                          out->result = result;
                          if (packet && packet->data) {
                            out->key = packet->key_frame;
                            out->bytes = packet->data->size();
                          }
                          std::move(quit).Run();
                        },
                        output, loop.QuitClosure()));
    loop.Run();
    ASSERT_TRUE(output->result) << "VEA callback timed out";
    // Linux and macOS query the driver's profile on the first frame.
    if (i == 0 && *output->result ==
                      Encoder::EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY) {
      GTEST_SKIP() << "Unsupported H.264 VEA profile for 1920x1080 at 30 fps";
    }
    ASSERT_EQ(*output->result, Encoder::EncodeResult::SUCCEEDED);
    if (i == 0 || resize) {
      EXPECT_TRUE(output->key);
    }
    const auto bytes = output->bytes;
    ASSERT_GT(bytes, 0u);
    if (i <= 1 || i >= 72) {
      const int expected = i == 1 ? 3313 : i == 74 ? 300 : target;
      const auto snapshot = diagnostics::Read();
      ASSERT_TRUE(snapshot.fields.contains("encoder_request_bps"));
      EXPECT_EQ(snapshot.fields.at("encoder_request_bps"),
                std::to_string(expected * 1000));
      std::printf("VEA frame=%d request_kbps=%d bytes=%zu\n", i, expected,
                  bytes);
    }
  }
  std::puts("PASS VEA startup, recovery, 25% cut, low cap and resize");
}
}  // namespace remote_desktop::test
