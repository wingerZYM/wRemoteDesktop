// Linked only into the test launcher. The GTK window, subprocess, pipes and
// stop signal are real; the child supplies deterministic session events.
#include <signal.h>
#include <unistd.h>

#include <cstdio>

#include "remote_desktop/app/linux/host_app.h"
#include "remote_desktop/viewer/viewer.h"

namespace remote_desktop {

int RunLinuxHostSession() { return 2; }

int RunViewer(std::string invitation) {
  sigset_t stop;
  sigemptyset(&stop);
  sigaddset(&stop, SIGTERM);
  if (sigprocmask(SIG_BLOCK, &stop, nullptr) != 0) {
    return 2;
  }
  if (invitation == "555555555555") {
    sleep(90);  // Stalled startup with SIGTERM blocked.
    return 2;
  }
  std::puts("REQUESTING\nCONSENT_REQUIRED");
  if (invitation == "222222222222") {
    std::puts("CONSENT_ACCEPTED\nCONNECTED\nFIRST_FRAME 640x480");
  } else if (invitation == "333333333333") {
    std::puts("CONSENT_DECLINED\nUNREACHABLE");
    return 1;
  } else if (invitation == "444444444444") {
    std::puts("CONSENT_ACCEPTED\nCONNECTED\nFIRST_FRAME 1280x720");
  } else if (invitation != "111111111111") {
    return 2;
  }

  std::fflush(stdout);
  int received;
  if (sigwait(&stop, &received) != 0) {
    return 2;
  }
  std::puts("CONNECTED\nUNREACHABLE");
  return 1;
}

}  // namespace remote_desktop
