#include "remote_desktop/app/shell.h"

#include "base/command_line.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/invitation.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace remote_desktop {

#if BUILDFLAG(IS_POSIX)
std::string SessionSignalingArgument() {
  const auto& command = *base::CommandLine::ForCurrentProcess();
  for (const char* name : {kSignalingServerSwitch, kSignalingConfigSwitch}) {
    if (command.HasSwitch(name))
      return "--" + std::string(name) + "=" + command.GetSwitchValueNative(name);
  }
  return {};
}
#endif

const char* InvitationStatus(std::string_view invitation) {
  if (invitation.empty())
    return Tr(Id::kPasteInvitation);
  return Invitation::Parse(invitation)
             ? Tr(Id::kValidInvitation)
             : Tr(Id::kInvalidInvitation);
}

}  // namespace remote_desktop
