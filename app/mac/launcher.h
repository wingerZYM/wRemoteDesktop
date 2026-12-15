#pragma once

namespace remote_desktop {

enum class MacRole { kHome, kHost, kViewer };
int RunMacDesktop(int argc, char** argv, MacRole initial = MacRole::kHome);

}  // namespace remote_desktop
