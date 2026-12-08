#pragma once

#include <string>
#include <string_view>
#include "base/files/file.h"

namespace remote_desktop {
base::File LockStateDirectory(const base::FilePath& dir);
bool ReadPrivateState(const base::FilePath& path, std::string& data);
bool WritePrivateState(const base::FilePath& path, std::string_view data);
void WaitForStop();
int RunSignalingService();
}  // namespace remote_desktop
