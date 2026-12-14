#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/bind_post_task.h"
#include "build/build_config.h"
#include "media/audio/audio_device_description.h"
#include "media/audio/audio_io.h"
#include "media/base/audio_bus.h"
#include "media/base/audio_parameters.h"
#include "media/base/audio_sample_types.h"
#include "remote_desktop/host/system_audio.h"
#include "remoting/proto/audio.pb.h"
#include "remoting/protocol/audio_source.h"

#if BUILDFLAG(IS_MAC)
#include "media/audio/mac/audio_loopback_input_mac.h"
#else
#include "remote_desktop/shared/posix/audio_manager.h"
#endif

namespace remote_desktop {
namespace {
class Loopback final : public remoting::protocol::AudioSource,
                       public media::AudioInputStream::AudioInputCallback {
 public:
  explicit Loopback(base::RepeatingClosure error) : error_(std::move(error)) {}
  ~Loopback() override {
    if (stream_) {
      if (started_) {
        stream_->Stop();
      }
      stream_.ExtractAsDangling()->Close();
    }
  }

  bool Start(const PacketCapturedCallback& callback) override {
    const media::AudioParameters params(
        media::AudioParameters::AUDIO_PCM_LOW_LATENCY,
        media::ChannelLayoutConfig::Stereo(), 48000, 480);
#if BUILDFLAG(IS_MAC)
    constexpr auto* device =
        media::AudioDeviceDescription::kLoopbackInputDeviceId;
    stream_ = media::CreateSCKAudioInputStream(
        params, device, base::DoNothing(),
        base::BindRepeating(
            [](media::AudioInputStream* stream) { delete stream; }));
#else
    // ALSA's default input can be a microphone. Only Pulse implements the
    // default speaker monitor, including the PipeWire PulseAudio server.
    if (audio_.get()->GetName() != "PulseAudio") {
      return false;
    }
    // 138 destroys the Pulse mainloop before its LoopbackManager unsubscribes.
    // Open the server's default monitor directly so Close releases the stream
    // before AudioManager shuts down, even if the session ends immediately.
    stream_ = audio_.get()->MakeAudioInputStream(params, "@DEFAULT_MONITOR@",
                                                 base::DoNothing());
#endif
    if (!stream_ ||
        stream_->Open() != media::AudioInputStream::OpenOutcome::kSuccess) {
      return false;
    }
    // OS callbacks run on a separate thread. Queued work from a closed device
    // must not reach the WebRTC source or affect a later opt-in.
    deliver_ = base::BindPostTaskToCurrentDefault(
        base::BindRepeating(&Loopback::Deliver, weak_.GetWeakPtr(), callback));
    failed_ = base::BindPostTaskToCurrentDefault(
        base::BindRepeating(&Loopback::Failed, weak_.GetWeakPtr()));
    stream_->Start(this);
    started_ = true;
    return true;
  }

 private:
  void OnData(const media::AudioBus* bus,
              base::TimeTicks capture_time,
              double,
              const media::AudioGlitchInfo&) override {
    if (bus->channels() != 2 || bus->frames() <= 0 || bus->frames() > 4800) {
      return;
    }
    std::vector<int16_t> pcm(bus->frames() * 2);
    bus->ToInterleaved<media::SignedInt16SampleTypeTraits>(bus->frames(),
                                                           pcm.data());
    auto packet = std::make_unique<remoting::AudioPacket>();
    packet->set_encoding(remoting::AudioPacket::ENCODING_RAW);
    packet->set_sampling_rate(remoting::AudioPacket::SAMPLING_RATE_48000);
    packet->set_channels(remoting::AudioPacket::CHANNELS_STEREO);
    packet->set_bytes_per_sample(remoting::AudioPacket::BYTES_PER_SAMPLE_2);
    packet->add_data(pcm.data(), pcm.size() * sizeof(int16_t));
    deliver_.Run(std::move(packet));
  }
  void Deliver(const PacketCapturedCallback& callback,
               std::unique_ptr<remoting::AudioPacket> packet) {
    callback.Run(std::move(packet));
  }
  void OnError() override { failed_.Run(); }
  void Failed() {
    auto notify = error_;
    notify.Run();
  }

#if BUILDFLAG(IS_LINUX)
  SessionAudioManager audio_;
#endif
  raw_ptr<media::AudioInputStream> stream_ = nullptr;
  bool started_ = false;
  PacketCapturedCallback deliver_;
  base::RepeatingClosure error_;
  base::RepeatingClosure failed_;
  base::WeakPtrFactory<Loopback> weak_{this};
};
}  // namespace

std::unique_ptr<remoting::protocol::AudioSource> CreateSystemAudioDevice(
    base::RepeatingClosure error) {
  return std::make_unique<Loopback>(std::move(error));
}
}  // namespace remote_desktop
