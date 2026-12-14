#include <objbase.h>

#include <array>
#include <string>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "remote_desktop/host/system_audio.h"
#include "remoting/host/audio_capturer.h"
#include "remoting/proto/audio.pb.h"

namespace remote_desktop {
namespace {
class WindowsSystemAudio final : public remoting::protocol::AudioSource {
 public:
  ~WindowsSystemAudio() override {
    capture_.reset();
    if (initialized_com_) {
      CoUninitialize();
    }
  }

  bool Start(const PacketCapturedCallback& callback) override {
    callback_ = callback;
    // 138 supplies an STA. 159 supplies a dedicated ordinary pool thread.
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    initialized_com_ = SUCCEEDED(hr);
    if (!initialized_com_ && hr != RPC_E_CHANGED_MODE) {
      return false;
    }
    capture_ = remoting::AudioCapturer::Create();
    return capture_ &&
           capture_->Start(base::BindRepeating(&WindowsSystemAudio::OnPacket,
                                               base::Unretained(this)));
  }

 private:
  void OnPacket(std::unique_ptr<remoting::AudioPacket> packet) {
    // WebrtcAudioSourceAdapter expects interleaved stereo. Windows supplies
    // the endpoint's channel count (mono headsets through surround speakers).
    const int channels = packet->channels();
    if (channels != 2) {
      if (channels < 1 || channels > 8 || packet->data_size() != 1) {
        return;
      }
      const auto& pcm = packet->data(0);
      const size_t frames = pcm.size() / (sizeof(int16_t) * channels);
      std::string stereo(frames * 2 * sizeof(int16_t), '\0');
      for (size_t i = 0; i < frames; ++i) {
        std::array<int16_t, 8> samples{};
        const size_t bytes = sizeof(int16_t) * channels;
        base::as_writable_byte_span(samples).first(bytes).copy_from(
            base::as_byte_span(pcm).subspan(i * bytes, bytes));
        std::array<int16_t, 2> output{samples[0],
                                      samples[channels == 1 ? 0 : 1]};
        if (channels > 2) {
          // Mix the centre equally and the surround lanes into their ear.
          std::array<int, 2> sum{2 * output[0] + samples[2],
                                 2 * output[1] + samples[2]};
          std::array<int, 2> weights{3, 3};
          for (int ch = 3; ch < channels; ++ch) {
            sum[ch % 2] += samples[ch];
            ++weights[ch % 2];
          }
          for (size_t ear = 0; ear < output.size(); ++ear) {
            output[ear] = static_cast<int16_t>(sum[ear] / weights[ear]);
          }
        }
        base::as_writable_byte_span(stereo)
            .subspan(i * sizeof(output), sizeof(output))
            .copy_from(base::as_byte_span(output));
      }
      packet->set_data(0, std::move(stereo));
      packet->set_channels(remoting::AudioPacket::CHANNELS_STEREO);
    }
    callback_.Run(std::move(packet));
  }

  PacketCapturedCallback callback_;
  bool initialized_com_ = false;
  std::unique_ptr<remoting::AudioCapturer> capture_;
};
}  // namespace

std::unique_ptr<remoting::protocol::AudioSource> CreateSystemAudioDevice(
    base::RepeatingClosure) {
  return std::make_unique<WindowsSystemAudio>();
}
}  // namespace remote_desktop
