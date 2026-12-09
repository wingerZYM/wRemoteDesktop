#include "remote_desktop/services/signaling/admission.h"

#include "base/files/file_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "remote_desktop/shared/tls.h"

namespace remote_desktop {

AdmissionPolicy::AdmissionPolicy() = default;
AdmissionPolicy::AdmissionPolicy(AdmissionPolicy&&) = default;
AdmissionPolicy& AdmissionPolicy::operator=(AdmissionPolicy&&) = default;
AdmissionPolicy::~AdmissionPolicy() = default;
SourceQuota::SourceQuota() = default;
SourceQuota::~SourceQuota() = default;

bool AdmissionPolicy::Authorizes(std::string_view authorization) const {
  if (authorization.empty())
    return allow_guests;
  if (grants.empty())
    return false;
  if (!authorization.starts_with("Bearer "))
    return false;
  const auto token = authorization.substr(7);
  if (!IsHostGrant(token))
    return false;
  // Only a digest is persisted on the server. Reading at admission makes an
  // atomic grant removal effective without restarting or disturbing leases.
  std::string expiry;
  int64_t seconds;
  return base::ReadFileToStringWithMaxSize(
             grants.AppendASCII("g-" + Fingerprint(token)), &expiry, 32) &&
         base::StringToInt64(base::TrimWhitespaceASCII(expiry, base::TRIM_ALL), &seconds) &&
         seconds > (base::Time::Now() - base::Time::UnixEpoch()).InSeconds();
}

bool SourceQuota::Exhausted(const std::string& source, unsigned limit,
                            base::TimeTicks now) {
  auto it = sources_.find(source);
  return it != sources_.end() && now < it->second.ends &&
         it->second.count >= limit;
}

void SourceQuota::Charge(const std::string& source, base::TimeTicks now) {
  constexpr size_t kMaxSources = 4096;
  while (!oldest_first_.empty()) {
    auto oldest = sources_.find(oldest_first_.front());
    if (oldest->second.ends > now)
      break;
    sources_.erase(oldest);
    oldest_first_.pop_front();
  }
  if (auto it = sources_.find(source); it != sources_.end()) {
    ++it->second.count;
    return;
  }
  if (sources_.size() == kMaxSources) {
    sources_.erase(oldest_first_.front());
    oldest_first_.pop_front();
  }
  sources_.emplace(source, Window{now + base::Minutes(1), 1});
  oldest_first_.push_back(source);
}

}  // namespace remote_desktop
