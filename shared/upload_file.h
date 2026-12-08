#ifndef REMOTE_DESKTOP_SHARED_UPLOAD_FILE_H_
#define REMOTE_DESKTOP_SHARED_UPLOAD_FILE_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_POSIX)
#include "base/files/scoped_file.h"
#endif

namespace remote_desktop {

inline constexpr size_t kUploadChunk = 32 * 1024;
bool ValidUploadName(const std::string& name);

// Owned by a sequenced file worker. An unfinished destination is
// delete-pending on Windows, including when the session process is killed.
class UploadFile {
 public:
  UploadFile();
  ~UploadFile();
  std::optional<uint64_t> OpenSource(base::FilePath path);
  std::optional<std::string> Read(size_t bytes);
  bool OpenDestination(base::FilePath path);
  bool Write(std::string bytes);
  bool Commit();

 private:
  base::File file_;
  base::FilePath destination_;
#if BUILDFLAG(IS_POSIX)
  base::ScopedFD directory_;
  std::string temporary_name_;
#endif
};

}  // namespace remote_desktop
#endif
