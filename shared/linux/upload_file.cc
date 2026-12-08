#include "remote_desktop/shared/upload_file.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#if BUILDFLAG(IS_LINUX)
#include <sys/syscall.h>
#elif BUILDFLAG(IS_MAC)
#include <stdio.h>
#endif
#include <unistd.h>

#include "base/posix/eintr_wrapper.h"
#include "base/uuid.h"

namespace remote_desktop {

UploadFile::~UploadFile() {
  if (!temporary_name_.empty())
    unlinkat(directory_.get(), temporary_name_.c_str(), 0);
}

std::optional<uint64_t> UploadFile::OpenSource(base::FilePath path) {
  // A user-selected FIFO must not block the file worker waiting for a writer.
  file_ = base::File(HANDLE_EINTR(open(path.value().c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)));
  struct stat info;
  if (!file_.IsValid() || fstat(file_.GetPlatformFile(), &info) ||
      !S_ISREG(info.st_mode) || info.st_size < 0)
    return std::nullopt;
  return info.st_size;
}

bool UploadFile::OpenDestination(base::FilePath path) {
  if (!path.IsAbsolute() || !ValidUploadName(path.BaseName().AsUTF8Unsafe()))
    return false;
  directory_.reset(HANDLE_EINTR(open(path.DirName().value().c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC)));
  if (!directory_.is_valid())
    return false;
  destination_ = path.BaseName();
  struct stat info;
  if (fstatat(directory_.get(), destination_.value().c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0 ||
      errno != ENOENT)
    return false;

#if BUILDFLAG(IS_LINUX)
  // An unnamed inode disappears even if the session process is killed.
  int unnamed = HANDLE_EINTR(openat(directory_.get(), ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
  if (unnamed >= 0) {
    file_ = base::File(unnamed);
    return true;
  }
  if (errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL && errno != ENOSYS)
    return false;
#endif
  std::string name = ".wrd-" + base::Uuid::GenerateRandomV4().AsLowercaseString() + ".part";
  int fd = HANDLE_EINTR(openat(directory_.get(), name.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600));
  if (fd < 0)
    return false;
  temporary_name_ = std::move(name);
  file_ = base::File(fd);
  return true;
}

bool UploadFile::Commit() {
  if (!file_.Flush())
    return false;
  const int dir = directory_.get();
  const char* name = destination_.value().c_str();
#if BUILDFLAG(IS_LINUX)
  if (temporary_name_.empty()) {
    const auto fd_path = "/proc/self/fd/" + std::to_string(file_.GetPlatformFile());
    return linkat(AT_FDCWD, fd_path.c_str(), dir, name, AT_SYMLINK_FOLLOW) == 0;
  }
  const int published = syscall(SYS_renameat2, dir, temporary_name_.c_str(), dir, name, RENAME_NOREPLACE);
#else
  const int published = renameatx_np(dir, temporary_name_.c_str(), dir, name, RENAME_EXCL);
#endif
  if (published == 0) {
    temporary_name_.clear();
    return true;
  }
  if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
    return false;
  // The destructor drops the staging link after publication.
  return linkat(dir, temporary_name_.c_str(), dir, name, 0) == 0;
}

}  // namespace remote_desktop
