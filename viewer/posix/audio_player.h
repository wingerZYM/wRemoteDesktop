#pragma once

#include "base/memory/weak_ptr.h"
#include "base/threading/sequence_bound.h"
#include "remoting/protocol/audio_stub.h"

namespace remote_desktop {
class PosixAudioPlayer final : public remoting::protocol::AudioStub {
 public:
  PosixAudioPlayer();
  ~PosixAudioPlayer() override;
  base::WeakPtr<AudioStub> GetWeakPtr() { return weak_.GetWeakPtr(); }
  void AllowPlayback() { allowed_ = true; }
  void ProcessAudioPacket(std::unique_ptr<remoting::AudioPacket> packet,
                          base::OnceClosure done) override;

 private:
  class Output;
  base::SequenceBound<Output> output_;
  bool allowed_ = false;
  base::WeakPtrFactory<PosixAudioPlayer> weak_{this};
};
}  // namespace remote_desktop
