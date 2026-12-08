#pragma once

#include <cstdio>
#include <string_view>
#include "base/compiler_specific.h"

namespace remote_desktop {

inline bool IsVersionQuery(int argc, char** argv) {
  // SAFETY: main supplies argc entries in argv. The size check covers index 1.
  return argc == 2 && std::string_view(UNSAFE_BUFFERS(argv[1])) == "--version";
}

inline int PrintProductVersion() {
  return std::puts(WRD_PROGRAM_NAME " " WRD_PRODUCT_VERSION) < 0 ? 1 : 0;
}

}  // namespace remote_desktop
