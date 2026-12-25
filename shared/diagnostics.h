#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/time/time.h"
#include "remote_desktop/shared/h264_observation.h"
#include "remote_desktop/shared/interaction_timing.h"
#include "remote_desktop/shared/video_sample.h"

namespace remote_desktop {
struct VideoFeedback;
struct VideoTuning;
struct HostLoad;
}

namespace remote_desktop::diagnostics {

// This is an allowlisted event store, not a collector of Chromium debug logs.
// Never pass invitations, SDP, file names, clipboard or chat text into it.
struct Event {
  double unix_ms;
  std::string name;
};
struct VideoRecord {
  double unix_ms;
  std::string json;
};
struct Snapshot {
  Snapshot();
  ~Snapshot();
  Snapshot(const Snapshot&);
  Snapshot& operator=(const Snapshot&);
  Snapshot(Snapshot&&) noexcept;
  Snapshot& operator=(Snapshot&&) noexcept;
  bool host = false;
  bool has_session = false;
  bool ended = false;
  double started_ms = 0;
  double captured_ms = 0;
  std::map<std::string, std::string> fields;
  std::vector<Event> events;
  std::deque<VideoRecord> video_samples;
  std::deque<VideoRecord> performance_samples;
};
struct Bundle {
  Bundle();
  ~Bundle();
  Bundle(const Bundle&);
  Bundle& operator=(const Bundle&);
  Bundle(Bundle&&) noexcept;
  Bundle& operator=(Bundle&&) noexcept;
  std::map<std::string, std::string> files;
  std::string Preview() const;
};

void SetRole(bool host);
void Begin(bool host);
void End(bool success);
void Observe(std::string_view status);
// IPC snapshots contain only metrics. Lifecycle events still use the existing
// launcher pipe, scoped to its attempt, and cannot be overwritten by a peer.
bool Import(std::string_view line);
std::string WireSnapshot();
std::string PeerSnapshot();
bool ImportPeer(std::string_view message);
Snapshot Read();
void VideoViewportSample(int desktop_w,
                         int desktop_h,
                         int viewer_w,
                         int viewer_h,
                         double scale_ms);
void WebrtcVideoRate(uint32_t target_bps, uint32_t adjusted_bps);
void VideoToolboxRate(int applied_bps);
// Separate launcher IPC only. Never included in PeerSnapshot.
std::string TakePerformanceSample();
void InputQueueDelay(bool keyboard, uint32_t ms);
void InputSent(InputKind kind, base::TimeTicks sent);
void InputEcho(base::TimeTicks sent,
               base::TimeTicks draw_start,
               base::TimeTicks draw_done,
               base::TimeDelta capture_wait = base::TimeDelta::Max());
void ReceivedFrame(int width, int height, uint64_t serial = 0);
void PaintedFrame(std::string_view renderer, uint64_t serial);
void EncodedFrame(size_t bytes,
                  int width,
                  int height,
                  bool key_frame = false,
                  bool stream_changed = false);
void EncoderRequest(int bps);
EncodedTotals ReadEncodedTotals();
// Capture completion times before viewport transforms or forced refreshes.
// Only timing is retained. No screen identifiers or damage rectangles.
void SourceCapture(int64_t capture_ms, bool changed);
void ResetSourceTiming();
// Monotonic timestamps for the one-shot Host request, before encoding.
void H264StopInput(int64_t arm_ms, int64_t input_ms);
// Returns a local, allowlisted replay record. Empty on a stale sample.
std::string RecordVideoInterval(const VideoReading& reading,
                                const std::optional<VideoInterval>& interval,
                                base::TimeTicks sampler_start,
                                const H264Observation::Sample& shadow = {});
void DeviceFeedback(const VideoFeedback& feedback, const VideoTuning& tuning,
                    std::string_view reason, const HostLoad& load);
void ClearAdaptation();
void ClearFeedback();
void Adaptation(std::string_view reason,
                std::string_view mode,
                uint32_t epoch,
                int hard,
                int initial_bps,
                int proposed,
                int applied,
                bool ok,
                int baseline,
                int excess,
                int retry,
                bool encoder_moving,
                bool capture_moving,
                uint64_t refined);
void VideoTiming(int bytes, double rtt_ms, double capture_ms, double encode_ms);

// All files are constructed from one frozen snapshot. No raw log or arbitrary
// file inclusion exists. SaveZip replaces its destination only after success.
Bundle MakeBundle(const Snapshot&, bool include_session, bool include_events);
bool SaveZip(const Bundle&, const base::FilePath& destination);
std::string VersionInfo(bool host);

}  // namespace remote_desktop::diagnostics
