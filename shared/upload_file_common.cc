#include "remote_desktop/shared/upload_file.h"

#include "base/containers/span.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "net/base/filename_util.h"

namespace remote_desktop {

UploadFile::UploadFile() = default;

bool ValidUploadName(const std::string& name) {
  if (name.empty() || name.size() > 1020 || !base::IsStringUTF8(name) ||
      name.find_first_of("/\\:<>|\"?*") != std::string::npos ||
      name.back() == '.' || name.back() == ' ')
    return false;
  for (unsigned char ch : name) {
    if (ch < 32 || ch == 127)
      return false;
  }
  return base::UTF8ToUTF16(name).size() <= 255 &&
         net::IsSafePortablePathComponent(base::FilePath::FromUTF8Unsafe(name));
}

std::optional<std::string> UploadFile::Read(size_t bytes) {
  std::string data(bytes, '\0');
  if (!file_.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(data)))
    return std::nullopt;
  return data;
}

bool UploadFile::Write(std::string bytes) {
  return file_.WriteAtCurrentPosAndCheck(base::as_byte_span(bytes));
}

}  // namespace remote_desktop
