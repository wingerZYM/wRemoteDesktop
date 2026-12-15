#include "remote_desktop/shared/posix/audio_manager.h"

#include "base/task/single_thread_task_runner.h"
#include "media/audio/audio_thread.h"

namespace remote_desktop {
namespace {
class SessionAudioThread final : public media::AudioThread {
 public:
  void Stop() override {}
  bool IsHung() const override { return false; }
  base::SingleThreadTaskRunner* GetTaskRunner() override {
    return runner_.get();
  }
  base::SingleThreadTaskRunner* GetWorkerTaskRunner() override {
    return runner_.get();
  }

 private:
  const scoped_refptr<base::SingleThreadTaskRunner> runner_ =
      base::SingleThreadTaskRunner::GetCurrentDefault();
};
}  // namespace
SessionAudioManager::SessionAudioManager()
    : manager_(
          media::AudioManager::Create(std::make_unique<SessionAudioThread>(),
                                      &logs_)) {}
SessionAudioManager::~SessionAudioManager() {
  manager_->Shutdown();
}
}  // namespace remote_desktop
