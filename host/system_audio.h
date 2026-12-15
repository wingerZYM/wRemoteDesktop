#pragma once

#include <memory>

#include "base/functional/callback_forward.h"

namespace remoting::protocol {
class AudioSource;
}

namespace remote_desktop {
// The audio track can be negotiated while its physical capture device is
// closed.
std::unique_ptr<remoting::protocol::AudioSource> CreateSwitchableSystemAudio();
std::unique_ptr<remoting::protocol::AudioSource> CreateSystemAudioDevice(
    base::RepeatingClosure on_error);
void SetAudioViewerAvailable(bool supported);
void SetHostAudioEnabled(bool enabled);
}  // namespace remote_desktop
