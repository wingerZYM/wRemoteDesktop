#pragma once

#include <string>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "remote_desktop/shared/video_sample.h"
#include "third_party/webrtc/api/scoped_refptr.h"

namespace webrtc {
class PeerConnectionInterface;
class RTCStatsReport;
}  // namespace webrtc

namespace remote_desktop {

// Lives on the Host PeerConnection's signaling sequence. Does not own the
// connection or change its rates.
class VideoStatsSampler {
 public:
  VideoStatsSampler();
  ~VideoStatsSampler();
  using Callback =
      base::RepeatingCallback<void(const VideoReading&,
                                   const std::optional<VideoInterval>&)>;
  void Start(webrtc::PeerConnectionInterface* peer, Callback callback);
  void Rebase();
  void Stop();

 private:
  void Poll(webrtc::PeerConnectionInterface* peer);
  void OnReport(webrtc::scoped_refptr<const webrtc::RTCStatsReport> report);

  Callback callback_;
  base::RepeatingTimer timer_;
  base::TimeTicks began_;
  base::TimeTicks pending_;
  std::string pair_id_;
  uint32_t pair_changes_ = 0;
  uint64_t route_ = 0;
  VideoIntervals intervals_;
  base::WeakPtrFactory<VideoStatsSampler> weak_{this};
};
}  // namespace remote_desktop
