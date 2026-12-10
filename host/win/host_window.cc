#include "remote_desktop/host/win/host_window.h"

#include <windows.h>

#include "base/functional/bind.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/system_audio.h"
#include "remote_desktop/host/session_files.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/win/conversation_panel.h"

namespace remote_desktop {
bool PollHostWindow(base::SequencedTaskRunner* network,
                    ConversationPanel& panel) {
  panel.Refresh(HostSessionFiles::CanSendFromHost());
  const bool online = Conversation::Get().online();
  static bool last_online = false;
  static uint64_t unread = 0;
  if (online != last_online || panel.unread() != unread) {
    last_online = online;
    unread = panel.unread();
    Status(online ? "CHAT_READY " + std::to_string(unread) : "CHAT_OFF");
  }
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  DWORD available = 0;
  if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
    return false;
  if (!available)
    return true;
  char command;
  DWORD read;
  if (!ReadFile(input, &command, 1, &read, nullptr) || read != 1)
    return false;
  if (command == kOpenChatCommand && online)
    panel.Toggle();
  else if (command == kEnableAudioCommand || command == kDisableAudioCommand)
    network->PostTask(FROM_HERE, base::BindOnce(&SetHostAudioEnabled,
                                                command == kEnableAudioCommand));
  else if (command == kSendFileCommand)
    network->PostTask(FROM_HERE,
                      base::BindOnce(&HostSessionFiles::SendFromHostWindow));
  else if (command != kOpenChatCommand)
    return false;
  return true;
}
}  // namespace remote_desktop
