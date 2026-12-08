#pragma once

#include <memory>
#include <string_view>

#include "base/functional/callback.h"
#include "remote_desktop/shared/clipboard_text.h"

namespace remote_desktop {

class TextClipboard {
 public:
  using OnCopy = base::RepeatingCallback<void(std::string_view)>;
  static std::unique_ptr<TextClipboard> Create(OnCopy on_copy);
  virtual ~TextClipboard() = default;
  virtual void Write(std::string_view text) = 0;
};

}  // namespace remote_desktop
