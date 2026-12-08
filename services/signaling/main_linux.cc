#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/files/important_file_writer.h"
#include "base/posix/eintr_wrapper.h"
#include "remote_desktop/services/signaling/service_platform.h"
#include "remote_desktop/shared/product_version.h"

namespace {
sigset_t service_signals;

bool IsPrivateFile(int fd) {
  struct stat info{};
  return fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
         info.st_uid == geteuid() && (info.st_mode & 077) == 0;
}
}  // namespace

namespace remote_desktop {
base::File LockStateDirectory(const base::FilePath& dir) {
  struct stat info{};
  if (stat(dir.value().c_str(), &info) || !S_ISDIR(info.st_mode) ||
      info.st_uid != geteuid() || (info.st_mode & 022))
    return {};
  base::File lock(HANDLE_EINTR(open(dir.AppendASCII("signaling.lock").value().c_str(),
                                   O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
  if (!lock.IsValid() || !IsPrivateFile(lock.GetPlatformFile()) ||
      flock(lock.GetPlatformFile(), LOCK_EX | LOCK_NB))
    return {};
  return lock;
}

bool ReadPrivateState(const base::FilePath& path, std::string& data) {
  base::File file(HANDLE_EINTR(open(path.value().c_str(), O_RDONLY | O_CLOEXEC |
                                                          O_NOFOLLOW | O_NONBLOCK)));
  if (!file.IsValid() || !IsPrivateFile(file.GetPlatformFile()))
    return false;
  base::ScopedFILE stream(base::FileToFILE(std::move(file), "rb"));
  return stream && base::ReadStreamToStringWithMaxSize(stream.get(), 16384, &data);
}

bool WritePrivateState(const base::FilePath& path, std::string_view data) {
  return base::ImportantFileWriter::WriteFileAtomically(path, data);
}

void WaitForStop() {
  int signal = 0;
  while (sigwait(&service_signals, &signal) == 0 && signal == SIGHUP) {
    // Writers reopen the configured path under Chromium's logging lock.
    logging::CloseLogFile();
    LOG(INFO) << "SIGNALING_LOG_REOPENED";
  }
}
}  // namespace remote_desktop

int main(int argc, char** argv) {
  if (remote_desktop::IsVersionQuery(argc, argv))
    return remote_desktop::PrintProductVersion();
  umask(0077);
  sigemptyset(&service_signals);
  sigaddset(&service_signals, SIGHUP);
  sigaddset(&service_signals, SIGTERM);
  sigaddset(&service_signals, SIGINT);
  if (pthread_sigmask(SIG_BLOCK, &service_signals, nullptr) ||
      signal(SIGPIPE, SIG_IGN) == SIG_ERR)
    return 1;
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  return remote_desktop::RunSignalingService();
}
