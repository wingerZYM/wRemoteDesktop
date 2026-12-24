// Exercise the real Host switches with an in-memory audio source only.
#include <memory>
#include <string_view>
#include <utility>
#include "testing/gtest/include/gtest/gtest.h"

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/single_thread_task_runner.h"
#include "remote_desktop/host/system_audio.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/system_audio.h"
#include "remoting/proto/audio.pb.h"
#include "remoting/protocol/audio_source.h"

namespace remote_desktop {
namespace {
using remoting::protocol::AudioSource;
enum class Mode { kNormal, kStartError, kRuntimeError };
Mode mode = Mode::kNormal;
int opens = 0;
int closes = 0;
int packets = 0;
std::string_view status;

class Device final : public AudioSource {
 public:
  explicit Device(base::RepeatingClosure failed) : failed_(std::move(failed)) {}
  ~Device() override { ++closes; }
  bool Start(const PacketCapturedCallback& callback) override {
    ++opens;
    if (mode == Mode::kStartError) {
      return false;
    }
    callback.Run(std::make_unique<remoting::AudioPacket>());
    if (mode == Mode::kRuntimeError) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                                  failed_);
    }
    return true;
  }

 private:
  base::RepeatingClosure failed_;
};

void CheckState(std::string_view expected,
                bool active,
                int attempts,
                int sent) {
  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(status == expected);
  status = {};
  EXPECT_TRUE(system_audio_requested.load() == active);
  EXPECT_TRUE(opens == attempts && opens - closes == static_cast<int>(active));
  EXPECT_TRUE(packets == sent);
}

void CheckConsent() {
  opens = closes = packets = 0;
  mode = Mode::kNormal;
  status = {};
  const auto receive = base::BindRepeating(
      [](std::unique_ptr<remoting::AudioPacket>) { ++packets; });
  auto host = CreateSwitchableSystemAudio();
  EXPECT_TRUE(host->Start(receive));
  SetAudioViewerAvailable(false);
  SetHostAudioEnabled(true);
  CheckState("AUDIO_UNAVAILABLE", false, 0, 0);
  host.reset();

  // Negotiation can finish before the audio sequence starts.
  host = CreateSwitchableSystemAudio();
  SetAudioViewerAvailable(true);
  SetHostAudioEnabled(true);
  CheckState("AUDIO_UNAVAILABLE", false, 0, 0);
  EXPECT_TRUE(host->Start(receive));
  CheckState("AUDIO_READY", false, 0, 0);
  SetHostAudioEnabled(true);
  CheckState("AUDIO_ON", true, 1, 1);
  SetHostAudioEnabled(true);
  CheckState("AUDIO_ON", true, 1, 1);
  SetHostAudioEnabled(false);
  CheckState("AUDIO_OFF", false, 1, 1);

  mode = Mode::kStartError;
  SetHostAudioEnabled(true);
  CheckState("AUDIO_ERROR", false, 2, 1);
  mode = Mode::kRuntimeError;
  SetHostAudioEnabled(true);
  CheckState("AUDIO_ERROR", false, 3, 2);
  mode = Mode::kNormal;
  SetHostAudioEnabled(true);
  CheckState("AUDIO_ON", true, 4, 3);
  host.reset();
  CheckState({}, false, 4, 3);

  // Neither an active device nor a queued command survives a disconnect.
  host = CreateSwitchableSystemAudio();
  EXPECT_TRUE(host->Start(receive));
  SetHostAudioEnabled(true);
  CheckState("AUDIO_UNAVAILABLE", false, 4, 3);
  SetAudioViewerAvailable(true);
  CheckState("AUDIO_READY", false, 4, 3);
  SetHostAudioEnabled(true);
  host.reset();
  CheckState({}, false, 4, 3);
}
}  // namespace

std::unique_ptr<AudioSource> CreateSystemAudioDevice(
    base::RepeatingClosure on_error) {
  return std::make_unique<Device>(std::move(on_error));
}

void Status(std::string_view line) {
  status = line;
}
}  // namespace remote_desktop

TEST(AudioConsentTest, ShareOnlyWithConsent) {
  base::AtExitManager at_exit;
  base::SingleThreadTaskExecutor executor;
  remote_desktop::CheckConsent();
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
