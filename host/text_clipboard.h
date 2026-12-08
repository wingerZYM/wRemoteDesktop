#pragma once

#include <memory>

#include "remoting/host/clipboard.h"

namespace remote_desktop {

// Start, updates and destruction run on the native clipboard's UI sequence.
std::unique_ptr<remoting::Clipboard> CreateHostTextClipboard();

}  // namespace remote_desktop
