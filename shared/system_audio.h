#pragma once

#include <atomic>
#include <optional>

namespace remote_desktop {
// Exchanged on the authenticated remoting control channel.
inline constexpr char kSystemAudioCapability[] = "wrd-system-audio";

// A negotiated Opus sender can reserve its full target even when no
// samples are being captured. Only the Host audio source owns this flag.
inline constinit std::atomic<bool> system_audio_requested{false};
inline constexpr int kIdleAudioBps = 12000;

enum class IdleAudioAction { kKeep, kLimit, kRestore };
constexpr IdleAudioAction IdleAudioBudget(bool low_rate,
                                          bool requested,
                                          bool limited_by_us,
                                          std::optional<int> maximum) {
  if (limited_by_us && maximum == kIdleAudioBps && (!low_rate || requested)) {
    return IdleAudioAction::kRestore;
  }
  if (!limited_by_us && !maximum && low_rate && !requested) {
    return IdleAudioAction::kLimit;
  }
  return IdleAudioAction::kKeep;
}
}  // namespace remote_desktop
