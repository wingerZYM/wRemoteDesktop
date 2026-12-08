#include "remote_desktop/shared/product_version.h"

#ifdef REMOTE_DESKTOP_HOST
#include "remote_desktop/app/linux/host_app.h"  // nogncheck: role-specific entry point
#else
#include "remote_desktop/app/linux/viewer_app.h"  // nogncheck: role-specific entry point
#endif

int main(int argc, char** argv) {
  if (remote_desktop::IsVersionQuery(argc, argv))
    return remote_desktop::PrintProductVersion();
#ifdef REMOTE_DESKTOP_HOST
  return remote_desktop::RunLinuxHost(argc, argv);
#else
  return remote_desktop::RunLinuxViewer(argc, argv);
#endif
}
