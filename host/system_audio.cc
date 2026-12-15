#include "remote_desktop/host/system_audio.h"

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include "base/mac/mac_util.h"
#endif
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/system_audio.h"
#include "remoting/protocol/audio_source.h"

namespace remote_desktop {
namespace {
// Each Host child owns one session. Only its private launcher pipe can open
// the device, after the client and the audio sequence have both become ready.
struct AudioCommands {
  base::Lock lock;
  base::RepeatingCallback<void(bool)> change GUARDED_BY(lock);
  bool supported GUARDED_BY(lock) = false;
};

AudioCommands& Commands() {
  static base::NoDestructor<AudioCommands> commands;
  return *commands;
}

class SystemAudioSource final : public remoting::protocol::AudioSource {
 public:
  ~SystemAudioSource() override {
    auto& commands = Commands();
    {
      base::AutoLock lock(commands.lock);
      system_audio_requested.store(false);
      commands.change.Reset();
      commands.supported = false;
    }
    capture_.reset();
  }

  bool Start(const PacketCapturedCallback& callback) override {
    callback_ = callback;
    auto& commands = Commands();
    base::AutoLock lock(commands.lock);
    commands.change = base::BindPostTaskToCurrentDefault(base::BindRepeating(
        &SystemAudioSource::SetEnabled, weak_.GetWeakPtr()));
    if (commands.supported) {
      Status("AUDIO_READY");
    }
    return true;
  }

 private:
  void SetEnabled(bool enabled) {
    if (!enabled) {
      capture_.reset();
      Status("AUDIO_OFF");
      return;
    }
    if (!capture_) {
      capture_ = CreateSystemAudioDevice(
          base::BindRepeating(&SystemAudioSource::Failed, weak_.GetWeakPtr()));
      if (capture_ && !capture_->Start(callback_)) {
        capture_.reset();
      }
    }
    if (!capture_) {
      system_audio_requested.store(false);
    }
    Status(capture_ ? "AUDIO_ON" : "AUDIO_ERROR");
  }

  void Failed() {
    system_audio_requested.store(false);
    capture_.reset();
    Status("AUDIO_ERROR");
  }

  PacketCapturedCallback callback_;
  std::unique_ptr<remoting::protocol::AudioSource> capture_;
  base::WeakPtrFactory<SystemAudioSource> weak_{this};
};
}  // namespace

std::unique_ptr<remoting::protocol::AudioSource> CreateSwitchableSystemAudio() {
#if BUILDFLAG(IS_MAC)
  if (base::mac::MacOSMajorVersion() < 13) {
    return nullptr;
  }
#endif
  return std::make_unique<SystemAudioSource>();
}

void SetAudioViewerAvailable(bool supported) {
  auto& commands = Commands();
  base::AutoLock lock(commands.lock);
  commands.supported = supported;
  if (supported && commands.change) {
    Status("AUDIO_READY");
  }
  if (!supported) {
    Status("AUDIO_UNAVAILABLE");
  }
}

void SetHostAudioEnabled(bool enabled) {
  auto& commands = Commands();
  base::AutoLock lock(commands.lock);
  if (commands.change && (commands.supported || !enabled)) {
    system_audio_requested.store(enabled);
    commands.change.Run(enabled);
  } else {
    Status("AUDIO_UNAVAILABLE");
  }
}
}  // namespace remote_desktop
