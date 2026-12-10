#include "remote_desktop/viewer/win/audio_player.h"

#include <algorithm>

#include "base/functional/callback_helpers.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/proto/audio.pb.h"

namespace remote_desktop {
WindowsAudioPlayer::WindowsAudioPlayer() = default;
WindowsAudioPlayer::~WindowsAudioPlayer() {
  Close();
}

bool WindowsAudioPlayer::Open(unsigned rate, unsigned channels) {
  if (device_ && rate_ == rate && channels_ == channels) {
    return true;
  }
  Close();
  if (base::TimeTicks::Now() < retry_after_) {
    return false;
  }
  WAVEFORMATEX format{};
  format.wFormatTag = WAVE_FORMAT_PCM;
  format.nChannels = channels;
  format.nSamplesPerSec = rate;
  format.wBitsPerSample = 16;
  format.nBlockAlign = channels * 2;
  format.nAvgBytesPerSec = rate * format.nBlockAlign;
  if (waveOutOpen(&device_, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) !=
      MMSYSERR_NOERROR) {
    retry_after_ = base::TimeTicks::Now() + base::Seconds(1);
    return false;
  }
  rate_ = rate;
  channels_ = channels;
  return true;
}

void WindowsAudioPlayer::Close() {
  if (!device_) {
    return;
  }
  waveOutReset(device_);
  for (auto& buffer : buffers_) {
    if (buffer.header.dwFlags & WHDR_PREPARED) {
      waveOutUnprepareHeader(device_, &buffer.header, sizeof(WAVEHDR));
    }
    buffer.header = {};
  }
  waveOutClose(device_);
  device_ = nullptr;
}

void WindowsAudioPlayer::ProcessAudioPacket(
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
      pcm.size() % (packet->channels() * 2) != 0) {
    return;
  }
  const bool audible =
      std::ranges::any_of(pcm, [](char byte) { return byte != 0; });
  if ((!device_ && !audible) ||
      !Open(packet->sampling_rate(), packet->channels())) {
    return;
  }
  for (auto& buffer : buffers_) {
    auto& header = buffer.header;
    if (header.dwFlags & WHDR_INQUEUE) {
      continue;
    }
    if (header.dwFlags & WHDR_PREPARED) {
      waveOutUnprepareHeader(device_, &header, sizeof(header));
    }
    buffer.data = std::move(*packet->mutable_data(0));
    header = {};
    header.lpData = buffer.data.data();
    header.dwBufferLength = static_cast<DWORD>(buffer.data.size());
    if (waveOutPrepareHeader(device_, &header, sizeof(header)) !=
            MMSYSERR_NOERROR ||
        waveOutWrite(device_, &header, sizeof(header)) != MMSYSERR_NOERROR) {
      Close();
      retry_after_ = base::TimeTicks::Now() + base::Seconds(1);
    } else if (!reported_ && audible) {
      reported_ = true;
      Status("AUDIO_PLAYING");
    }
    return;
  }
}
}  // namespace remote_desktop
