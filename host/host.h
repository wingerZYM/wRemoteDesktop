#pragma once

namespace remote_desktop {
inline constexpr char kEnableAudioCommand = 'A';
inline constexpr char kDisableAudioCommand = 'a';
inline constexpr char kOpenChatCommand = 'C';
inline constexpr char kSendFileCommand = 'F';
int RunHost();
}  // namespace remote_desktop
