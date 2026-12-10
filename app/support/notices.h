#pragma once
#include <string>
namespace remote_desktop::support {
// 0 = project license, 1 = third-party text, 2 = original Rust HTML,
// 3 = Rust plain text for native readers. Exports preserve the original files.
std::string Notice(int index);
}  // namespace remote_desktop::support
