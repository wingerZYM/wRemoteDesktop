#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "remote_desktop/shared/h264_send_budget.h"
#include "remote_desktop/shared/video_sample.h"
#include "third_party/webrtc/api/scoped_refptr.h"

namespace webrtc {
class PeerConnectionInterface;
class RTCStatsReport;
}  // namespace webrtc

namespace remote_desktop {

// Runs on the signaling sequence. Both roles can resolve ICE diagnostics.
// Only the Host starts periodic video sampling.
class VideoStatsSampler {
 public:
  VideoStatsSampler();
  ~VideoStatsSampler();
  using Callback =
      base::RepeatingCallback<void(const VideoReading&,
                                   const std::optional<VideoInterval>&)>;
  void Start(webrtc::PeerConnectionInterface* peer, Callback callback);
  void Selected(webrtc::PeerConnectionInterface* peer,
                std::string_view local,
                std::string_view remote);
  void Rebase();
  void Stop();

 private:
  using Request = H264SendBudget::Request;
  void CancelCandidateCheck();
  void CheckCandidate(
      webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer,
      std::string local);
  void OnCandidate(std::string local,
                   webrtc::scoped_refptr<const webrtc::RTCStatsReport> report);
  void Poll();
  void ScheduleRecheck(Request request, int64_t skipped_ms);
  void PollRecheck(Request request);
  void OnRecheck(Request request,
                 int64_t requested_ms,
                 webrtc::scoped_refptr<const webrtc::RTCStatsReport> report);
  VideoReading Read(const webrtc::RTCStatsReport& report, bool supplemental);
  void OnReport(webrtc::scoped_refptr<const webrtc::RTCStatsReport> report);

  raw_ptr<webrtc::PeerConnectionInterface> peer_ = nullptr;
  Callback callback_;
  H264SendBudget::Schedule schedule_;
  base::OneShotTimer candidate_check_;
  uint32_t selection_ = 0;
  base::OneShotTimer recheck_;
  base::TimeTicks last_poll_;
  base::RepeatingTimer timer_;
  base::TimeTicks began_;
  base::TimeTicks pending_;
  std::string pair_id_;
  uint32_t pair_changes_ = 0;
  uint64_t route_ = 0;
  VideoIntervals intervals_;
  // Video counters may reset without ICE selecting a different pair.
  base::WeakPtrFactory<VideoStatsSampler> candidate_weak_{this};
  base::WeakPtrFactory<VideoStatsSampler> weak_{this};
};
}  // namespace remote_desktop
