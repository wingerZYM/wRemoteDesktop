// Run the player and capture modes in separate processes on a QA desktop.
// Capture checks only packet counts and the presence of the generated 1 kHz
// tone. No audio samples are logged or saved.
#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/system_audio.h"
#include "remote_desktop/viewer/posix/audio_player.h"
#include "remoting/proto/audio.pb.h"
#include "remoting/protocol/audio_source.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
using remote_desktop::SetHostAudioEnabled;
using remoting::AudioPacket;

void RunFor(base::TimeDelta duration) {
  base::RunLoop loop;
  base::OneShotTimer finish;
  finish.Start(FROM_HERE, duration, loop.QuitClosure());
  loop.Run();
}

constexpr double Phase(size_t frame) {
  return 2 * std::numbers::pi * (frame % 48) / 48;
}

int PlayTone() {
  remote_desktop::PosixAudioPlayer player;
  player.AllowPlayback();
  const auto start = base::TimeTicks::Now();
  base::RepeatingTimer tone;
  tone.Start(
      FROM_HERE, base::Milliseconds(10),
      base::BindRepeating(
          [](remote_desktop::PosixAudioPlayer& player, base::TimeTicks start) {
            // The first enabled phase exercises mono Opus output; the second
            // exercises stereo. Both should reach the same default output
            // device.
            const bool mono = base::TimeTicks::Now() - start < base::Seconds(6);
            const int channels = mono ? 1 : 2;
            std::vector<int16_t> pcm(480 * channels);
            for (size_t i = 0; i < pcm.size(); ++i) {
              pcm[i] =
                  static_cast<int16_t>(2000 * std::sin(Phase(i / channels)));
            }
            auto packet = std::make_unique<AudioPacket>();
            packet->set_channels(mono ? AudioPacket::CHANNELS_MONO
                                      : AudioPacket::CHANNELS_STEREO);
            packet->set_sampling_rate(AudioPacket::SAMPLING_RATE_48000);
            packet->set_encoding(AudioPacket::ENCODING_RAW);
            packet->set_bytes_per_sample(AudioPacket::BYTES_PER_SAMPLE_2);
            packet->add_data(pcm.data(), pcm.size() * sizeof(int16_t));
            player.ProcessAudioPacket(std::move(packet), {});
          },
          std::ref(player), start));
  RunFor(base::Seconds(14));
  return 0;
}

int CheckLoopback() {
  auto source = remote_desktop::CreateSwitchableSystemAudio();
  if (!source) {
    return 1;
  }
  size_t packets = 0;
  size_t tones = 0;
  if (!source->Start(base::BindRepeating(
          [](size_t& packets, size_t& tones, std::unique_ptr<AudioPacket> pkt) {
            ++packets;
            const auto& data = pkt->data(0);
            std::vector<int16_t> pcm(data.size() / 2);
            base::as_writable_byte_span(pcm).copy_from(
                base::as_byte_span(data));
            double sine = 0, cosine = 0;
            for (size_t i = 0; i < pcm.size() / 2; ++i) {
              sine += pcm[2 * i] * std::sin(Phase(i));
              cosine += pcm[2 * i] * std::cos(Phase(i));
            }
            if (std::hypot(sine, cosine) > 15 * pcm.size()) {
              ++tones;
            }
          },
          std::ref(packets), std::ref(tones)))) {
    return 1;
  }
  remote_desktop::SetAudioViewerAvailable(true);
  for (int stage = 0; stage < 4; ++stage) {
    const bool enabled = stage % 2 != 0;
    if (stage) {
      SetHostAudioEnabled(enabled);
    }
    RunFor(base::Milliseconds(400));
    packets = tones = 0;
    RunFor(base::Milliseconds(1600));
    std::printf("stage=%d packets=%zu tone_packets=%zu\n", stage, packets,
                tones);
    std::fflush(stdout);
    if (enabled ? tones < 10 : packets != 0) {
      return 1;
    }
  }
  SetHostAudioEnabled(false);
  base::RunLoop().RunUntilIdle();
  return 0;
}
}  // namespace

TEST(PosixAudioDevice, ToneOrLoopback) {
  const auto& args = *base::CommandLine::ForCurrentProcess();
  if (args.HasSwitch("play-test-tone")) {
    EXPECT_EQ(PlayTone(), 0);
  } else if (args.HasSwitch("check-loopback")) {
    EXPECT_EQ(CheckLoopback(), 0);
  } else {
    GTEST_SKIP() << "Requires an explicit audio device mode";
  }
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::AtExitManager at_exit;
  base::CommandLine::Init(argc, argv);
  base::SingleThreadTaskExecutor io(base::MessagePumpType::IO);
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("wRDAudioTest");
  int result = RUN_ALL_TESTS();
  base::ThreadPoolInstance::Get()->FlushForTesting();
  base::ThreadPoolInstance::Get()->Shutdown();
  return result == 0 && testing::UnitTest::GetInstance()->skipped_test_count()
             ? 2
             : result;
}
