#include "remote_desktop/app/mac/launcher.h"
#include "remote_desktop/shared/product_version.h"

int main(int argc, char** argv) {
  if (remote_desktop::IsVersionQuery(argc, argv)) {
    return remote_desktop::PrintProductVersion();
  }
  @autoreleasepool {
    return remote_desktop::RunMacDesktop(argc, argv);
  }
}
