#pragma once

#include "base/time/time.h"
#include "remote_desktop/shared/adaptive_video.h"
#include "remote_desktop/shared/video_feedback.h"

namespace remoting::protocol {
struct IceConfig;
class PeerConnectionControls;
}

namespace remote_desktop {

// The generated PeerConnectionWrapper owns this state. The session and
// transport exchange controls on the same signaling sequence.
class HostVideo {
 public:
  HostVideo();
  using Controls = remoting::protocol::PeerConnectionControls;
  static bool Enabled();
  static bool FeedbackEnabled();
  static bool QualityEnabled();
  bool check_relay_config(bool relay_only) const {
    return relay_only && write_ && table_ && options_.quality && !fixed_rate_;
  }
  static bool StreamRelaysOnly(const remoting::protocol::IceConfig& config);
  bool ReceiveFeedback(std::string_view wire, bool modes);
  bool ReceiveQuality(std::string_view wire);
  VideoTuning tuning() const;
  bool low_rate() const { return low_rate_; }
  bool limit_idle_audio() const { return low_rate_ || time_ < burst_until_; }
  bool retain_idle_audio_limit() const { return time_ < idle_audio_until_; }
  void InterruptDevice();
  static HostVideo* Find(Controls* controls);
  void Attach(Controls* controls);
  void Detach();
  void LocalPath(bool relay, std::string_view protocol);
  bool Receive(std::string_view message);
  bool tcp() const;
  bool active() const { return tcp() && down_.generation; }
  bool write() const { return active() && write_; }
  bool table() const { return write() && table_; }
  const Downlink& downlink() const { return down_; }
  VideoRates Rates(bool relay,
                   std::string_view protocol,
                   int kbps,
                   std::optional<int> minimum,
                   std::optional<int> maximum);
  bool Sample(const VideoReading& reading,
              const std::optional<VideoInterval>& sample);
  void Log(int applied, bool ok) const;
  void Failed(int safe);
  uint32_t epoch() const { return epoch_; }

 private:
  void Reset();
  void ResetScale();
  void UpdateNetworkScale(const VideoReading& reading,
                          const std::optional<VideoInterval>& sample,
                          bool visible,
                          bool unchanged,
                          bool stopped);
  bool low_rate_ = false;
  int64_t idle_audio_until_ = -1;
  int64_t burst_until_ = -1;
  int64_t scale_since_ = -1;
  int64_t last_capacity_ = -1;
  const void* key_ = nullptr;
  bool write_ = false;
  bool table_ = false;
  bool refine_ = false;
  bool fixed_rate_ = false;
  VideoPath local_ = VideoPath::kUnknown;
  Downlink down_;
  base::TimeTicks received_;
  DevicePolicy device_;
  DeviceOptions options_;
  HostLoad load_;
  base::TimeTicks sampled_;
  NetworkPolicy policy_;
  VideoDecision decision_;
  // Cap just before the first network sample of this route. The window
  // may have already narrowed and widened again before that sample.
  int initial_bps_ = 0;
  int hard_ = kTcpVideoMaxBps;
  uint32_t epoch_ = 0;
  uint64_t encoder_generation_ = 0;
  uint64_t motion_ = 0;
  int64_t time_ = 0;
  bool encoder_moving_ = false;
  bool capture_moving_ = false;
  uint32_t stream_ = 0;
  uint32_t visible_stream_ = 0;
};

}  // namespace remote_desktop
