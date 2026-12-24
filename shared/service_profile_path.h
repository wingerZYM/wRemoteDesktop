#pragma once

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/path_service.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include "base/apple/bundle_locations.h"
#endif

namespace remote_desktop {
// Only the implicit sidecar. Explicit settings have higher priority.
inline base::FilePath ServiceSidecar() {
#if BUILDFLAG(IS_MAC)
  auto path = base::apple::MainBundlePath();
#else
  base::FilePath path;
  if (!base::PathService::Get(base::FILE_EXE, &path)) {
    return {};
  }
#endif
  return path.DirName().AppendASCII("signaling.conf");
}
}  // namespace remote_desktop
