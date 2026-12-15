#include "remote_desktop/viewer/posix/audio_player.h"

#include <algorithm>
#include <atomic>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "media/audio/audio_io.h"
#include "media/base/audio_fifo.h"
#include "media/base/audio_parameters.h"
#include "media/base/audio_sample_types.h"
#include "remote_desktop/shared/posix/audio_manager.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/proto/audio.pb.h"

namespace remote_desktop {
class PosixAudioPlayer::Output final
    : public media::AudioOutputStream::AudioSourceCallback {
 public:
  Output() {
    // AudioManagerMac posts device and power initialization to this sequence.
    // Play calls may already be queued when SequenceBound constructs us.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&Output::Ready, weak_.GetWeakPtr()));
  }
  ~Output() override { Close(); }

  void Play(std::unique_ptr<remoting::AudioPacket> packet,
            base::TimeTicks received) {
    if (!ready_ ||
        base::TimeTicks::Now() - received > base::Milliseconds(150)) {
      return;
    }
    const int rate = packet->sampling_rate();
    if (failed_.exchange(false) || rate != rate_) {
      Close();
    }
    if (!stream_) {
      if (base::TimeTicks::Now() < retry_) {
        return;
      }
      retry_ = base::TimeTicks::Now() + base::Seconds(1);
      const media::AudioParameters params(
          media::AudioParameters::AUDIO_PCM_LOW_LATENCY,
          media::ChannelLayoutConfig::Stereo(), rate, rate / 100);
      stream_ =
          audio_.get()->MakeAudioOutputStream(params, "", base::DoNothing());
      if (!stream_ || !stream_->Open()) {
        if (stream_) {
          stream_.ExtractAsDangling()->Close();
        }
        return;
      }
      rate_ = rate;
      stream_->Start(this);
    }
    const auto& pcm = packet->data(0);
    std::vector<int16_t> samples(pcm.size() / sizeof(int16_t));
    base::as_writable_byte_span(samples).copy_from(base::as_byte_span(pcm));
    const int channels = packet->channels();
    auto block = media::AudioBus::Create(2, samples.size() / channels);
    if (channels == 1) {
      // WebRTC may decode an Opus track as mono even on a stereo device.
      auto left = block->channel_span(0);
      std::ranges::transform(samples, left.begin(), [](int16_t sample) {
        return media::SignedInt16SampleTypeTraits::ToFloat(sample);
      });
      block->channel_span(1).copy_from(left);
    } else {
      block->FromInterleaved<media::SignedInt16SampleTypeTraits>(
          samples.data(), block->frames());
    }
    {
      base::AutoLock lock(lock_);
      if (fifo_.frames() + block->frames() > fifo_.max_frames()) {
        fifo_.Clear();
      }
      fifo_.Push(block.get());
    }
    // Only Play touches reported_. Keep the audio callback independent of
    // the launcher pipe, which may block while writing a status line.
    if (!reported_ &&
        std::ranges::any_of(samples, [](int16_t s) { return s != 0; })) {
      reported_ = true;
      Status("AUDIO_PLAYING");
    }
  }

 private:
  void Ready() { ready_ = true; }
  int OnMoreData(base::TimeDelta,
                 base::TimeTicks,
                 const media::AudioGlitchInfo&,
                 media::AudioBus* dest) override {
    dest->Zero();
    base::AutoLock lock(lock_);
    int frames = std::min<size_t>(fifo_.frames(), dest->frames());
    if (frames) {
      fifo_.Consume(dest, 0, frames);
    }
    return dest->frames();
  }
  void OnError(ErrorType) override { failed_.store(true); }
  void Close() {
    if (stream_) {
      stream_->Stop();
      stream_.ExtractAsDangling()->Close();
      base::AutoLock lock(lock_);
      fifo_.Clear();
    }
  }

  SessionAudioManager audio_;
  raw_ptr<media::AudioOutputStream> stream_ = nullptr;
  base::Lock lock_;
  media::AudioFifo fifo_ GUARDED_BY(lock_){2, 5760};
  bool reported_ = false;
  int rate_ = 0;
  std::atomic_bool failed_{false};
  base::TimeTicks retry_;
  bool ready_ = false;
  base::WeakPtrFactory<Output> weak_{this};
};

PosixAudioPlayer::PosixAudioPlayer() = default;
PosixAudioPlayer::~PosixAudioPlayer() = default;
void PosixAudioPlayer::ProcessAudioPacket(
    std::unique_ptr<remoting::AudioPacket> packet,
    base::OnceClosure done) {
  base::ScopedClosureRunner completion(std::move(done));
  if (!allowed_ || packet->encoding() != remoting::AudioPacket::ENCODING_RAW ||
      packet->bytes_per_sample() != 2 || packet->data_size() != 1 ||
      (packet->channels() != 1 && packet->channels() != 2) ||
      (packet->sampling_rate() != 44100 && packet->sampling_rate() != 48000)) {
    return;
  }
  const auto& pcm = packet->data(0);
  if (pcm.empty() || pcm.size() > 1920 ||
      pcm.size() % (2 * packet->channels())) {
    return;
  }
  if (!output_) {
    if (std::ranges::none_of(pcm, [](char byte) { return byte != 0; })) {
      return;
    }
    output_ = base::SequenceBound<Output>(
        base::ThreadPool::CreateSingleThreadTaskRunner(
            {base::MayBlock(), base::TaskPriority::USER_BLOCKING}));
  }
  output_.AsyncCall(&Output::Play)
      .WithArgs(std::move(packet), base::TimeTicks::Now());
}
}  // namespace remote_desktop
