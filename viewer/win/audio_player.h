#pragma once

#include <windows.h>

#include <mmsystem.h>

#include <array>
#include <string>

#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "remoting/protocol/audio_stub.h"

namespace remote_desktop {
class WindowsAudioPlayer final : public remoting::protocol::AudioStub {
 public:
  WindowsAudioPlayer();
  ~WindowsAudioPlayer() override;
  base::WeakPtr<AudioStub> GetWeakPtr() { return weak_.GetWeakPtr(); }
  void AllowPlayback() { allowed_ = true; }
  void ProcessAudioPacket(std::unique_ptr<remoting::AudioPacket> packet,
                          base::OnceClosure done) override;

 private:
  bool Open(unsigned rate, unsigned channels);
  void Close();
  struct Buffer {
    WAVEHDR header{};
    std::string data;
  };
  // WebRTC delivers bursts of five 10 ms blocks. Bound the device queue so a
  // delayed UI thread cannot build up seconds of stale sound.
  std::array<Buffer, 12> buffers_;
  HWAVEOUT device_ = nullptr;
  unsigned rate_ = 0;
  unsigned channels_ = 0;
  bool allowed_ = false;
  bool reported_ = false;
  base::TimeTicks retry_after_;
  base::WeakPtrFactory<WindowsAudioPlayer> weak_{this};
};
}  // namespace remote_desktop
