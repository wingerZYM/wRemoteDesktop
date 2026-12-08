#include "remote_desktop/shared/product_version.h"

#ifdef REMOTE_DESKTOP_HOST
#include "remote_desktop/app/mac/host_app.h"
#else
#include "remote_desktop/app/mac/viewer_app.h"
#endif

int main(int argc, char** argv) {
  if (remote_desktop::IsVersionQuery(argc, argv))
    return remote_desktop::PrintProductVersion();
  @autoreleasepool {
#ifdef REMOTE_DESKTOP_HOST
    return remote_desktop::RunMacHost(argc, argv);
#else
    return remote_desktop::RunMacViewer(argc, argv);
#endif
  }
}
