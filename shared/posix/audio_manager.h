#pragma once

#include <memory>

#include "media/audio/audio_manager.h"
#include "media/audio/fake_audio_log_factory.h"

namespace remote_desktop {
// Owns an AudioManager on the session's dedicated audio sequence.
class SessionAudioManager {
 public:
  SessionAudioManager();
  ~SessionAudioManager();
  media::AudioManager* get() { return manager_.get(); }

 private:
  media::FakeAudioLogFactory logs_;
  std::unique_ptr<media::AudioManager> manager_;
};
}  // namespace remote_desktop
