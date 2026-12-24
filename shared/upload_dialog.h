#ifndef REMOTE_DESKTOP_SHARED_UPLOAD_DIALOG_H_
#define REMOTE_DESKTOP_SHARED_UPLOAD_DIALOG_H_

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include "build/build_config.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"

#if BUILDFLAG(IS_MAC)
#include "base/task/sequenced_task_runner.h"
#endif

namespace remote_desktop {
class UploadDialog {
 public:
  using Picked = base::OnceCallback<void(base::FilePath)>;
  virtual ~UploadDialog() = default;
  virtual void Show(bool sender, std::string name, uint64_t size,
                    Picked picked, base::OnceClosure cancel) = 0;
  virtual void Offered(const std::string& name, uint64_t size) {}
  // The final write can still fail to publish. Only the result is terminal.
  static int Percent(uint64_t confirmed, uint64_t size) {
    return size ? std::min(99, static_cast<int>(100.0 * confirmed / size)) : 0;
  }
  virtual void Progress(uint64_t bytes, uint64_t size) = 0;
  // The end marker commits the transfer. A successful receipt is still pending.
  virtual void Saving() {}
  enum class Failure { kNone, kRead, kWrite, kSave };
  // The path stays local. Only the generic protocol error goes to the peer.
  virtual void Outcome(std::string_view status, Failure failure,
                       const base::FilePath& saved_path);
  virtual void Result(std::string_view status) {}
};
#if BUILDFLAG(IS_WIN)
std::unique_ptr<UploadDialog> MakeUploadDialog();
#elif BUILDFLAG(IS_MAC)
std::unique_ptr<UploadDialog> MakeMacHostUploadDialog(
    scoped_refptr<base::SequencedTaskRunner> ui);
#endif
}
#endif
