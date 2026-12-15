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
    if (command.HasSwitch(name)) {
      return "--" + std::string(name) + "=" +
             command.GetSwitchValueNative(name);
    }
  }
  return {};
}

std::vector<std::string> SessionVideoArguments(bool host) {
  base::CommandLine child(base::CommandLine::NO_PROGRAM);
  AppendSessionVideoSwitches(*base::CommandLine::ForCurrentProcess(), host,
                             child);
  // The launcher supplies argv[0].
  return {child.argv().begin() + 1, child.argv().end()};
}
#endif

void AppendSessionVideoSwitches(const base::CommandLine& source,
                                bool host,
                                base::CommandLine& child) {
  if (host) {
    const auto mode = source.GetSwitchValueASCII("wrd-adaptive-video");
    if (mode == "off" || mode == "observe" || mode == "on") {
      child.AppendSwitchASCII("wrd-adaptive-video", mode);
    }
    for (const char* flag :
         {"wrd-video-size-table", "wrd-video-refine", "wrd-video-fixed-rate",
          "wrd-video-feedback", "wrd-video-fps", "wrd-video-resolution",
          "wrd-video-quality"}) {
      if (source.HasSwitch(flag)) {
        child.AppendSwitch(flag);
      }
    }
  } else {
    child.CopySwitchesFrom(source, {"wrd-video-receive-bps"});
  }
}

const char* InvitationStatus(std::string_view invitation) {
  if (invitation.empty()) {
    return Tr(Id::kPasteInvitation);
  }
  return Invitation::Parse(invitation) ? Tr(Id::kValidInvitation)
                                       : Tr(Id::kInvalidInvitation);
}

}  // namespace remote_desktop
