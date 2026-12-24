#pragma once

#include <array>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/threading/platform_thread.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/shared/adaptive_video.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/h264_send_budget.h"
#include "remote_desktop/shared/video_feedback.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/openh264/src/codec/api/wels/codec_api.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

namespace remote_desktop::test {

// Synthetic 8x8 text cells. No desktop, permissions, network or input files.
constexpr bool Ink(int x, int y) {
  constexpr std::array<std::array<int, 8>, 4> glyphs = {{
      {0x44, 0x44, 0x44, 0x7c, 0x44, 0x44, 0x44, 0},
      {0x38, 0x44, 0x04, 0x08, 0x10, 0x20, 0x7c, 0},
      {0x38, 0x40, 0x40, 0x78, 0x44, 0x44, 0x38, 0},
      {0x08, 0x18, 0x28, 0x48, 0x7c, 0x08, 0x08, 0},
  }};
  const unsigned index = (x / 8 + y / 16 * 37) * 2654435761u;
  return y % 16 < 8 && (glyphs[index >> 30][y % 8] & (128 >> (x % 8)));
}

// Score only text cells in the decoded limited-range Y plane. This is an
// encoder probe, not the end-to-end Viewer crop or the display's clock.
inline double TextScore(const uint8_t* y_plane, int stride) {
  CHECK(y_plane && stride >= 2048);
  // SAFETY: the decoder returned a 2048x1080 Y plane with this row stride.
  auto plane =
      UNSAFE_BUFFERS(base::span(y_plane, size_t{1079} * stride + 2048));
  double total = 0;
  for (int row = 0; row < 16; ++row) {
    for (int col = 0; col < 48; ++col) {
      double a = 0, b = 0, aa = 0, bb = 0, ab = 0;
      for (int i = 0; i < 64; ++i) {
        const int x = 832 + col * 8 + i % 8;
        const int y = 416 + row * 16 + i / 8;
        const double u = Ink(x, y) ? 16 : 235;
        const double v = plane[y * stride + x];
        a += u;
        b += v;
        aa += u * u;
        bb += v * v;
        ab += u * v;
      }
      a /= 64;
      b /= 64;
      total += (2 * a * b + 6.5025) * (2 * (ab / 64 - a * b) + 58.5225) /
               ((a * a + b * b + 6.5025) *
                ((aa + bb) / 64 - a * a - b * b + 58.5225));
    }
  }
  return total / (16 * 48);
}

// Simulate STOPACK, then the Host arming a one-shot request and the next
// encoder input consuming it. Both durations are measured on the same clock.
// Only the second interval is bounded by the request lifetime.
inline base::TimeTicks WaitForStopKey(int confirm_ms, int dispatch_ms) {
  CHECK_GE(confirm_ms, 0);
  CHECK_GE(dispatch_ms, 0);
  const auto ack = base::TimeTicks::Now().since_origin().InMilliseconds();
  base::PlatformThread::Sleep(base::Milliseconds(confirm_ms));
  const auto arm = base::TimeTicks::Now().since_origin().InMilliseconds();
  stop_key_deadline_ms.store(arm + kStopKeyLifetimeMs);
  base::PlatformThread::Sleep(base::Milliseconds(dispatch_ms));
  const auto start = base::TimeTicks::Now();
  const auto input = start.since_origin().InMilliseconds();
  CHECK(TakeStopKey(input));
  std::printf("STOP_ORIGIN arm_ms=%lld input_ms=%lld\n",
              static_cast<long long>(arm - ack),
              static_cast<long long>(input - ack));
  return start;
}

enum class StopCadence { kPlanned, kSparse, kNextFrame };

// The series keeps the VEA, rate controller and refresh state between stops.
// An independent decoder must be able to start at each new stop key.
struct H264StopStream {
  H264StopStream();
  ~H264StopStream();

  std::shared_ptr<H264Refresh> refresh;
  std::unique_ptr<remoting::WebrtcVideoEncoder> encoder;
  StopCadence cadence = StopCadence::kPlanned;
  int page = 0;
  int deltas = 0;
};

// Inject cumulative counters only. Keep the real encoder clock, smoothing,
// HRD, key size, refresh decisions and independent decoder unchanged.
inline void SeedH264Recheck(int64_t now, uint64_t key_bytes, int sent) {
  auto& budget = H264SendBudget::Get();
  budget.Reset();
  VideoReading sample;
  sample.encoded = diagnostics::ReadEncodedTotals();
  sample.time_ms = now - 1000;
  sample.streams["video"].payload = 2000;
  VideoInterval key;
  key.duration_ms = 1000;
  key.encoded_bytes = key_bytes;
  key.frames = key.keys = 1;
  key.primary_bytes = 2000;
  budget.Observe(sample, key, now - 1000, (now - 1000) * 1000, {});
  sample.time_ms = now;
  sample.streams["video"].payload += 45000;  // 360 kbit/s
  VideoInterval draining;
  draining.duration_ms = 1000;
  draining.primary_bytes = 45000;
  budget.Observe(sample, draining, now, now * 1000,
                 base::BindRepeating(
                     [](VideoReading extra, int bytes,
                        H264SendBudget::Request request, int64_t skipped) {
                       extra.time_ms = skipped + 500;
                       extra.streams["video"].payload += bytes;
                       H264SendBudget::Get().Update(
                           request, extra, extra.time_ms, extra.time_ms * 1000);
                     },
                     sample, sent));
}

inline void CheckH264Stop(bool late_key,
                          bool probe_tail,
                          int quarters,
                          int recovery_kbps = 354,
                          bool measure_origin = false,
                          H264StopStream* series = nullptr,
                          int recheck_bytes = 0,
                          bool early = false) {
  using Encoder = remoting::WebrtcVideoEncoder;
  const webrtc::DesktopSize size(2048, 1080);
  H264StopStream single;
  auto& stream = series ? *series : single;
  auto& refresh = stream.refresh;
  auto& encoder = stream.encoder;
  if (!encoder) {
    diagnostics::Begin(true);
    refresh = std::make_shared<H264Refresh>();
    // Rate trials also exercise the Host factory's lazy hardware selection.
    encoder = series || recovery_kbps == 354
                  ? CreateVeaEncoder(webrtc::kVideoCodecH264, size, 30, refresh)
                  : CreateDesktopH264Encoder(nullptr, {}, refresh);
    ASSERT_TRUE(encoder);
  }
  const int page = series ? ++stream.page : 0;
  const bool jitter = stream.cadence != StopCadence::kPlanned;
  ISVCDecoder* decoder = nullptr;
  ASSERT_EQ(WelsCreateDecoder(&decoder), 0L);
  std::unique_ptr<ISVCDecoder, decltype(&WelsDestroyDecoder)> owned(
      decoder, WelsDestroyDecoder);
  int threads = 0;
  ASSERT_EQ(decoder->SetOption(DECODER_OPTION_NUM_OF_THREADS, &threads), 0L);
  SDecodingParam settings{};
  settings.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
  ASSERT_EQ(decoder->Initialize(&settings), 0L);
  base::ScopedClosureRunner cleanup(base::BindOnce(
      [](ISVCDecoder* decoder, bool single) {
        decoder->Uninitialize();
        allow_h264_refinement.store(false);
        if (single)
          adaptive_video_fps.store(0);
      },
      base::Unretained(decoder), !series));
  adaptive_video_fps.store(30);
  const auto requested = h264_recheck_requested.load();
  const auto admitted = h264_recheck_allowed.load();
  const auto skipped = h264_budget_skipped.load();
  const auto limited = h264_budget_limited.load();
  int deltas = 0;
  int keys = 0;
  // OpenH264 may buffer Main-profile pictures. Score each output against
  // the metadata of its input, including pictures released at end of stream.
  struct Picture {
    int ms;
    int64_t ready_us;
    bool key;
    int qp;
    size_t bytes;
  };
  std::vector<Picture> pictures;
  size_t decoded = 0;
  auto score = [&](const SBufferInfo& image, const uint8_t* plane) {
    if (!image.iBufferStatus) {
      return;
    }
    ASSERT_LT(decoded, pictures.size());
    ASSERT_EQ(image.uiOutYuvTimeStamp, decoded + 1);
    const auto& layout = image.UsrData.sSystemBuffer;
    ASSERT_EQ(layout.iWidth, size.width());
    ASSERT_EQ(layout.iHeight, size.height());
    const auto& p = pictures[decoded++];
    std::printf(
        "STOP late=%d ms=%d key=%d qp=%d bytes=%zu text=%.5f tail=%d "
        "ready_us=%lld\n",
        late_key, p.ms, p.key, p.qp, p.bytes,
        TextScore(plane, layout.iStride[0]), p.ms > kH264RefineWindowMs,
        static_cast<long long>(p.ready_us));
  };
  // Milliseconds since the stop IDR. Simulate a late key request and
  // one blocked refinement interval. Hold the allocation schedule fixed.
  std::printf("STOP_BEGIN late=%d quarters=%d tail=%d kbps=%d", late_key,
              quarters, probe_tail, recovery_kbps);
  if (series) {
    std::printf(" page=%d", page);
  }
  std::printf("\n");
  auto start =
      measure_origin ? WaitForStopKey(1000, 500) : base::TimeTicks::Now();
  if (series) {
    start += base::Milliseconds(1500);
  }
  const std::vector<int> ticks =
      early ? std::vector<int>{0,    3200, 3750, 4300, 4850, 5000, 5930,
                               6491, 6524, 6557, 7052, 7085, 7646}
            : std::vector<int>{-1500, -1000, -500, 0,    3200, 3750,
                               4300,  4850,  5000, 6000, 6550, 7100,
                               7650,  8200,  8750, 9300, 9850};
  int early_checks = 0;
  for (int ms : ticks) {
    const bool motion = ms < 0;
    if (motion && !series) {
      continue;
    }
    const bool extra = ms > kH264RefineWindowMs;
    if (extra && !probe_tail) {
      break;
    }
    const bool key =
        !ms || (ms == 5000 && late_key) || (page == 1 && ms == -1500);
    const bool allowed = ms >= 3200 && ms != 5000;
    allow_h264_refinement.store(allowed);
    auto frame = std::make_unique<webrtc::BasicDesktopFrame>(size);
    if (motion) {
      frame->mutable_updated_region()->SetRect(
          webrtc::DesktopRect::MakeSize(size));
    }
    // SAFETY: BasicDesktopFrame owns height rows of width BGRA pixels.
    auto pixels = UNSAFE_BUFFERS(base::span(
        frame->data(), static_cast<size_t>(frame->stride()) * size.height()));
    for (int y = 0; y < size.height(); ++y) {
      for (int x = 0; x < size.width(); ++x) {
        const size_t offset = y * frame->stride() + 4 * x;
        // Change the surrounding load while keeping every scored cell.
        const bool draw =
            quarters == 4 ||
            (y >= 272 && y < 816 && (quarters == 2 || (x >= 512 && x < 1536)));
        bool ink = draw && Ink(x, y);
        // Keep the central 768 text cells identical across pages. Each pair
        // scrolls three rows, then switches to a different surrounding load.
        if (series && (x < 832 || x >= 1216 || y < 416 || y >= 672)) {
          const int row = y + (page % 2 ? 0 : 48) + (motion ? -ms / 125 : 0);
          if (page == 3 || page == 4) {
            ink = Ink(x, row + 2) || (x / 8 % 3 == 0 && Ink(x, row + 10));
          } else {
            ink = Ink(x + (y / 16 % 8) * 11, row);
          }
          if (page >= 5 && x < 768) {
            pixels[offset] = (x + 2 * row) % 256;
            pixels[offset + 1] = (2 * x + row) % 256;
            pixels[offset + 2] = (x / 32 + row / 24) % 5 < 2 ? 35 : 210;
            pixels[offset + 3] = 255;
            continue;
          }
        }
        const uint8_t c = ink ? 0 : 255;
        pixels[offset] = pixels[offset + 1] = pixels[offset + 2] = c;
        pixels[offset + 3] = 255;
      }
    }
    Encoder::FrameParams params;
    params.key_frame = key;
    params.fps = 30;
    params.duration = base::Hertz(30);
    params.bitrate_kbps = motion      ? 4800
                          : !ms       ? 55
                          : ms < 5000 ? 155
                          : ms < 6000 ? 185
                                      : recovery_kbps;
    base::RunLoop loop;
    base::OneShotTimer timeout;
    timeout.Start(FROM_HERE, base::Seconds(8), loop.QuitClosure());
    bool completed = false;
    std::unique_ptr<Encoder::EncodedFrame> packet;
    // Delay alternating inputs. A late attempt can make the next nominal
    // slot early, even though both are 550 ms apart on the plan.
    const int slip =
        jitter && (ms == 3200 || ms == 4300 || ms == 6000 || ms == 7100) ? 18
                                                                         : 0;
    const auto wait =
        start + base::Milliseconds(ms + slip) - base::TimeTicks::Now();
    if (wait.is_positive()) {
      base::PlatformThread::Sleep(wait);
    }
    auto now = base::TimeTicks::Now();
    if (jitter && !ms) {
      start = now;
    }
    const auto origin = start.since_origin().InMilliseconds();
    bool scheduled = false;
    for (int attempt = 0;; ++attempt) {
      const auto tick =
          (jitter || early) ? now.since_origin().InMilliseconds() : origin + ms;
      scheduled = refresh->Capture(tick, motion, key, true, allowed,
                                   refinement_epoch.load(), !ms);
      if (!jitter || !allowed) {
        break;
      }
      const bool retry = stream.cadence == StopCadence::kNextFrame;
      std::printf("STOP_TICK ms=%d at_ms=%lld next_frame=%d scheduled=%d\n", ms,
                  static_cast<long long>(tick - origin), retry, scheduled);
      if (scheduled || !retry || attempt >= 2 ||
          tick - origin >= kH264RefineWindowMs) {
        break;
      }
      // Simulate another unchanged capture. Never resubmit an accepted input
      // or bypass the normal refresh, rate-control or deadline checks.
      base::PlatformThread::Sleep(base::Milliseconds(33));
      now = base::TimeTicks::Now();
    }
    ASSERT_EQ(refresh->budget().has_value(),
              late_key && ms > 5000 && !extra && scheduled);
    if (extra) {
      // Probe the driver directly without extending the production window.
      // None of these frames can count toward normal refinement success.
      ASSERT_TRUE(!scheduled);
    } else if (!scheduled) {
      continue;
    }
    if (auto candidate = refresh->candidate();
        candidate && candidate->early_kbps) {
      ASSERT_TRUE(early);
      ASSERT_LE(++early_checks, 1);
      std::printf("STOP_EARLY ms=%d ceiling=%d\n", ms, candidate->early_kbps);
    }
    if (recheck_bytes && ms == 6550) {
      ASSERT_TRUE(refresh->budget());
      SeedH264Recheck(origin + ms, refresh->budget()->key_bytes, recheck_bytes);
    }
    encoder->Encode(
        std::move(frame), params,
        base::BindOnce(
            [](bool* completed, std::unique_ptr<Encoder::EncodedFrame>* out,
               base::OnceClosure quit, Encoder::EncodeResult status,
               std::unique_ptr<Encoder::EncodedFrame> frame) {
              EXPECT_EQ(status, Encoder::EncodeResult::SUCCEEDED);
              *completed = true;
              *out = std::move(frame);
              std::move(quit).Run();
            },
            &completed, &packet, loop.QuitClosure()));
    loop.Run();
    // Record availability before decoding. The decoder can buffer a frame
    // until the next input or the final flush several seconds later.
    const auto ready_us = (base::TimeTicks::Now() - start).InMicroseconds();
    ASSERT_TRUE(completed);
    if (!packet) {
      ASSERT_TRUE(!key);
      if (scheduled) {
        refresh->Completed(false);
      }
      std::printf("STOP late=%d ms=%d skipped tail=%d\n", late_key, ms, extra);
      continue;
    }
    ASSERT_GT(packet->quantizer, 0);  // Require external H.264 rate control.
    ASSERT_EQ(packet->key_frame, key);
    ASSERT_TRUE(packet->data && packet->data->size());
    if (scheduled) {
      if (auto budget = refresh->budget()) {
        ASSERT_LT(packet->quantizer, budget->best_qp);
        ASSERT_LE(packet->quantizer, 48);
        if (packet->quantizer > 46) {
          ASSERT_EQ(budget->best_qp, 51);
        }
      }
      refresh->Completed(true, packet->data->size(), packet->quantizer,
                         packet->key_frame);
    }
    if (motion) {
      continue;
    }
    pictures.push_back(
        {ms, ready_us, key, packet->quantizer, packet->data->size()});
    SBufferInfo image{};
    image.uiInBsTimeStamp = pictures.size();
    uint8_t* planes[3]{};
    const auto status = decoder->DecodeFrameNoDelay(
        packet->data->data(), packet->data->size(), planes, &image);
    std::printf("STOP_DECODE ms=%d status=%d output=%d\n", ms,
                static_cast<int>(status), image.iBufferStatus);
    ASSERT_TRUE(status == dsErrorFree);
    score(image, planes[0]);
    if (key) {
      ++keys;
    } else if (scheduled) {
      ++deltas;
    }
  }
  int eos = 1;
  ASSERT_EQ(decoder->SetOption(DECODER_OPTION_END_OF_STREAM, &eos), 0L);
  int remaining = 0;
  ASSERT_EQ(decoder->GetOption(DECODER_OPTION_NUM_OF_FRAMES_REMAINING_IN_BUFFER,
                               &remaining),
            0L);
  ASSERT_GE(remaining, 0);
  ASSERT_EQ(static_cast<size_t>(remaining), pictures.size() - decoded);
  for (int i = 0; i < remaining; ++i) {
    SBufferInfo image{};
    uint8_t* planes[3]{};
    ASSERT_TRUE(decoder->FlushFrame(planes, &image) == dsErrorFree);
    score(image, planes[0]);
  }
  ASSERT_EQ(decoded, pictures.size());
  ASSERT_EQ(keys, late_key ? 2 : 1);
  const auto skips = h264_budget_skipped.load() - skipped;
  const auto limits = h264_budget_limited.load() - limited;
  if (early) {
    ASSERT_EQ(h264_recheck_requested.load(), requested);
    ASSERT_GT(deltas, 0);
    std::printf("STOP_EARLY_END checks=%d\n", early_checks);
  } else if (recheck_bytes) {
    H264SendBudget::Get().Reset();
    const int expected = recheck_bytes == 35000   ? 46
                         : recheck_bytes == 26000 ? 47
                         : recheck_bytes == 21000 ? 48
                                                  : 0;
    ASSERT_EQ(h264_recheck_requested.load() - requested, 1u);
    ASSERT_EQ(h264_recheck_allowed.load() - admitted, expected ? 1u : 0u);
    ASSERT_EQ(deltas, expected ? 1 : 0);
    if (expected) {
      ASSERT_FALSE(pictures.empty());
      ASSERT_EQ(pictures.back().ms, 7100);
      ASSERT_EQ(pictures.back().qp, expected);
    }
    std::printf("STOP_RECHECK primary=%d allowed=%d\n", recheck_bytes, deltas);
  } else if (series) {
    // A previous page can leave enough HRD debt to suppress this whole stop.
    series->deltas += deltas;
  } else {
    ASSERT_TRUE(deltas > 0 || (late_key && recovery_kbps == 354 && skips > 0));
  }
  ASSERT_TRUE(late_key || (!skips && !limits));
  std::printf("STOP_BUDGET skipped=%llu limited=%llu\n",
              static_cast<unsigned long long>(skips),
              static_cast<unsigned long long>(limits));
  std::printf("STOP_END frames=%zu\n", decoded);
}

inline void CheckH264StopSeries(StopCadence cadence = StopCadence::kPlanned) {
  H264StopStream stream;
  stream.cadence = cadence;
  for (int i = 0; i < 6; ++i) {
    const bool repeat = i >= 4;
    CheckH264Stop(repeat, false, 4, repeat ? 354 : 215, false, &stream);
  }
  ASSERT_GT(stream.deltas, 0);
  adaptive_video_fps.store(0);
}
}  // namespace remote_desktop::test
