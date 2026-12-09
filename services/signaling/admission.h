#pragma once

#include <deque>
#include <map>
#include <string>
#include <string_view>

#include "base/files/file_path.h"
#include "base/time/time.h"

namespace remote_desktop {

struct AdmissionPolicy {
  AdmissionPolicy();
  AdmissionPolicy(AdmissionPolicy&&);
  AdmissionPolicy& operator=(AdmissionPolicy&&);
  ~AdmissionPolicy();
  // Guest access is opt-in. Supplied credentials must still validate.
  base::FilePath grants;
  bool allow_guests = false;
  std::string trusted_proxy;
  unsigned max_rooms = 6;
  unsigned max_workers = 32;
  unsigned opens_per_minute = 60;
  unsigned misses_per_minute = 120;
  unsigned guest_opens_per_minute = 10;
  unsigned max_guest_rooms_per_source = 2;

  bool Authorizes(std::string_view authorization) const;
};

// Accessed under the room mutex. Each operation has its own quota.
class SourceQuota {
 public:
  SourceQuota();
  ~SourceQuota();
  bool Exhausted(const std::string& source, unsigned limit, base::TimeTicks now);
  void Charge(const std::string& source, base::TimeTicks now);

 private:
  struct Window {
    base::TimeTicks ends;
    unsigned count = 0;
  };
  std::map<std::string, Window> sources_;
  // Fixed windows expire in insertion order. One entry per tracked source.
  std::deque<std::string> oldest_first_;
};

}  // namespace remote_desktop
