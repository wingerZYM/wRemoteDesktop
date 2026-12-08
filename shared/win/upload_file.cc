#include "remote_desktop/shared/upload_file.h"

#include <windows.h>

#include <vector>

#include "base/containers/span.h"
#include "base/uuid.h"

namespace remote_desktop {

UploadFile::~UploadFile() = default;

std::optional<uint64_t> UploadFile::OpenSource(base::FilePath path) {
  file_ = base::File(path, base::File::FLAG_OPEN | base::File::FLAG_READ |
                               base::File::FLAG_WIN_EXCLUSIVE_WRITE);
  base::File::Info info;
  if (!file_.IsValid() || !file_.GetInfo(&info) || info.is_directory ||
      info.size < 0 || GetFileType(file_.GetPlatformFile()) != FILE_TYPE_DISK)
    return std::nullopt;
  return info.size;
}

bool UploadFile::OpenDestination(base::FilePath path) {
  if (!path.IsAbsolute() || !ValidUploadName(path.BaseName().AsUTF8Unsafe()))
    return false;
  destination_ = std::move(path);
  const auto temp = destination_.DirName().AppendASCII(
      ".wrd-" + base::Uuid::GenerateRandomV4().AsLowercaseString() + ".part");
  file_ = base::File(temp, base::File::FLAG_CREATE | base::File::FLAG_WRITE |
                               base::File::FLAG_WIN_EXCLUSIVE_WRITE |
                               base::File::FLAG_CAN_DELETE_ON_CLOSE);
  if (!file_.IsValid())
    return false;
  if (!file_.DeleteOnClose(true)) {
    file_.Close();
    DeleteFileW(temp.value().c_str());
    return false;
  }
  return true;
}

bool UploadFile::Commit() {
  // Rename by the open handle; never replace another file that appeared
  // while the transfer was in progress.
  const DWORD bytes = destination_.value().size() * sizeof(wchar_t);
  std::vector<uint8_t> storage(sizeof(FILE_RENAME_INFO) + bytes);
  auto buffer = base::span(storage);
  buffer.subspan(offsetof(FILE_RENAME_INFO, FileNameLength), sizeof(bytes))
      .copy_from(base::byte_span_from_ref(bytes));
  buffer.subspan(offsetof(FILE_RENAME_INFO, FileName), bytes)
      .copy_from(base::as_byte_span(destination_.value()));
  if (!file_.Flush() || !file_.DeleteOnClose(false))
    return false;
  if (!SetFileInformationByHandle(file_.GetPlatformFile(), FileRenameInfo,
                                  storage.data(), storage.size())) {
    file_.DeleteOnClose(true);
    return false;
  }
  file_.Close();
  return true;
}

}  // namespace remote_desktop
