#pragma once

#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "remote_desktop/shared/video_feedback.h"
#include "third_party/webrtc/api/scoped_refptr.h"

namespace webrtc {
class PeerConnectionInterface;
class RTCStatsReport;
}  // namespace webrtc

namespace remote_desktop {

// Owned by ViewerConnectionToHost on the signaling/UI sequence. A selection
// or route change invalidates the pending receiver-scoped GetStats callback.
class ViewerFeedback {
 public:
  ViewerFeedback();
  ~ViewerFeedback();
  void Reset();
  std::optional<std::string> QualityChange(const std::string& track,
                                           uint32_t route,
                                           bool visible,
                                           Quality quality) const;
  void Poll(webrtc::PeerConnectionInterface* peer,
            const std::string& track,
            uint32_t route,
            bool visible,
            Quality quality,
            base::OnceCallback<void(std::string)> send);

 private:
  friend class ViewerFeedbackTest;
  std::optional<VideoFeedback> ReadReport(const webrtc::RTCStatsReport& report,
                                          base::TimeTicks now);
  struct Totals {
    Totals();
    Totals(const Totals&);
    Totals& operator=(const Totals&);
    uint32_t ssrc;
    uint32_t complete;
    uint32_t decoded;
    uint32_t pli;
    uint64_t decode_us;
    uint64_t submitted;
    uint64_t errors;
    uint64_t silent;
    uint64_t fallbacks;
    uint64_t paints;
    uint64_t paint_us;
    base::TimeTicks at;
  };
  void OnStats(base::OnceCallback<void(std::string)> send,
               webrtc::scoped_refptr<const webrtc::RTCStatsReport> report);
  uint32_t route_ = 0;
  uint32_t stream_ = 0;
  uint32_t seq_ = 0;
  bool visible_ = false;
  bool interrupted_ = false;
  Quality mode_ = Quality::kAuto;
  std::string track_;
  std::optional<Totals> last_;
  base::TimeTicks next_;
  base::TimeTicks pending_;
  base::WeakPtrFactory<ViewerFeedback> weak_{this};
};

}  // namespace remote_desktop
