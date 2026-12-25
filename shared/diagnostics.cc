#include "remote_desktop/shared/diagnostics.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/system/sys_info.h"
#include "base/values.h"
#include "build/build_config.h"
#include "remote_desktop/shared/adaptive_video.h"
#include "remote_desktop/shared/video_feedback.h"
#include "remote_desktop/shared/video_measurements.h"
#include "third_party/zlib/google/zip.h"

remote_desktop::VideoMeasurements::VideoMeasurements() = default;

namespace remote_desktop::diagnostics {
Snapshot::Snapshot() = default;
Snapshot::~Snapshot() = default;
Snapshot::Snapshot(const Snapshot&) = default;
Snapshot& Snapshot::operator=(const Snapshot&) = default;
Snapshot::Snapshot(Snapshot&&) noexcept = default;
Snapshot& Snapshot::operator=(Snapshot&&) noexcept = default;
Bundle::Bundle() = default;
Bundle::~Bundle() = default;
Bundle::Bundle(const Bundle&) = default;
Bundle& Bundle::operator=(const Bundle&) = default;
Bundle::Bundle(Bundle&&) noexcept = default;
Bundle& Bundle::operator=(Bundle&&) noexcept = default;
namespace {
#if WRD_CHROMIUM_MAJOR >= 145
using Dict = base::DictValue;
#else
using Dict = base::Value::Dict;
#endif
constexpr size_t kMaxEvents = 2048;
constexpr size_t kMaxVideoSamples = 900;
constexpr std::string_view kVideoPrefix = "VIDEO_SAMPLE ";
constexpr std::string_view kPerformancePrefix = "PERF_SAMPLE ";
constexpr size_t kPerformanceSeconds = 60;
constexpr size_t kMaxWire = 3072;
constexpr size_t kMaxArchive = 10 * 1024 * 1024;
constexpr std::string_view kEvents[] = {"STARTING",
                                        "READY",
                                        "REQUESTING",
                                        "CONNECTING",
                                        "CONNECTED",
                                        "FIRST_FRAME",
                                        "DISCONNECTED",
                                        "LOCAL_DISCONNECT",
                                        "CANCELED",
                                        "PROCESS_EXIT",
                                        "PROCESS_ERROR",
                                        "CONSENT_REQUIRED",
                                        "CONSENT_ACCEPTED",
                                        "CONSENT_DECLINED",
                                        "CONSENT_TIMEOUT",
                                        "NO_DESKTOP",
                                        "PERMISSIONS_REQUIRED",
                                        "DISPLAY_BUSY",
                                        "CONSENT_ERROR",
                                        "CONFIG_ERROR",
                                        "INVALID",
                                        "CODE_UNAVAILABLE",
                                        "CERT_INVALID",
                                        "PIN_MISMATCH",
                                        "ADMISSION_DENIED",
                                        "RATE_LIMIT",
                                        "CAPACITY_FULL",
                                        "UNREACHABLE",
                                        "HOST_ERROR",
                                        "CONNECTION_FAILED",
                                        "AUDIO_ON",
                                        "AUDIO_OFF",
                                        "AUDIO_ERROR",
                                        "AUDIO_UNAVAILABLE",
                                        "VIDEO_ENCODER",
                                        "VIDEO_ENCODER_PATH",
                                        "VIDEO_VEA_FALLBACK",
                                        "VIDEO_LIMIT",
                                        "VIDEO_SENDER_LIMIT",
                                        "VIDEO_ENCODER_FALLBACK",
                                        "VIDEO_DECODER",
                                        "VIDEO_DECODER_FALLBACK",
                                        "ICE_RESOLVED",
                                        "ICE_SELECTED",
                                        "REVOKED"};
constexpr std::string_view kBackends[] = {"libaom",
                                          "libvpx",
                                          "OpenH264",
                                          "hardware",
                                          "software",
                                          "D3D11",
                                          "MediaFoundation-software",
                                          "dav1d",
                                          "VideoToolbox-hardware",
                                          "VideoToolbox-software",
                                          "VA-API"};
constexpr std::string_view kReasons[] = {"unsupported-profile",
                                         "encode-error",
                                         "keyframe-dropped",
                                         "timeout",
                                         "configure",
                                         "decode",
                                         "decode-error",
                                         "unsupported",
                                         "hardware-unavailable",
                                         "injected",
                                         "configure-failed",
                                         "decode-failed",
                                         "pipeline",
                                         "output",
                                         "format",
                                         "forced",
                                         "test-failure",
                                         "initialization",
                                         "no-output",
                                         "hardware-error"};
template <size_t N>
bool Contains(const std::string_view (&items)[N], std::string_view value) {
  return std::ranges::find(items, value) != std::end(items);
}
std::string Json(const Dict& dict) {
  std::string result;
  base::JSONWriter::Write(dict, &result);
  return result;
}
const char* Architecture() {
#if defined(ARCH_CPU_ARM64)
  return "arm64";
#elif defined(ARCH_CPU_X86_64)
  return "x64";
#else
  return "unknown";
#endif
}
double Now() {
  return base::Time::Now().InMillisecondsFSinceUnixEpoch();
}
struct Sample {
  base::TimeTicks at;
  int receive = 0, paint = 0, encode = 0;
  size_t bytes = 0;
};
// The last change can be the capture *after* the source stopped. Keep its
// predecessor too. Neither capture edge is a timestamp from the source.
struct SourceTiming {
  int64_t previous_ms = 0;
  int64_t changed_ms = 0;
  int64_t quiet_ms = 0;
  int64_t last_ms = 0;
};
constexpr int kMaxCaptureGapMs = 250;

struct Fallback {
  unsigned count = 0;
  base::TimeTicks at;
};
struct Performance {
  base::TimeTicks start;
  base::TimeTicks interval;
  InteractionTiming timing;
  int encoded = 0;
  Fallback encoder;
  Fallback vea;
};
struct Store {
  base::Lock lock;
  Snapshot view;
  Performance perf;
  std::deque<Sample> samples;
  base::TimeTicks began;
  base::TimeTicks peer_reported;
  uint32_t ice_generation = 0;
  uint64_t painted = 0;
  bool has_painted = false;
  bool imported = false;
  bool has_bytes = false;
  EncodedTotals encoded;
  // Never block capture on formatting the diagnostics snapshot.
  base::Lock capture_lock;
  SourceTiming source;
  struct StopInput {
    int64_t arm_ms;
    int64_t input_ms;
    SourceTiming source;
  };
  std::optional<StopInput> stop_input;
  unsigned sender_count = 0;
  unsigned sender_failures = 0;
};
Store& Get() {
  static base::NoDestructor<Store> store;
  return *store;
}
void EventLocked(Store& s, std::string_view name) {
  const double now = Now();
  // Keep every pair selection, even when ICE switches twice in a second.
  // Continue coalescing repeated backend and lifecycle notifications.
  if (name != "ICE_SELECTED" && !s.view.events.empty() &&
      s.view.events.back().name == name &&
      now - s.view.events.back().unix_ms < 1000) {
    return;
  }
  s.view.events.push_back({now, std::string(name)});
  while (s.view.events.size() > kMaxEvents ||
         (!s.view.events.empty() &&
          now - s.view.events.front().unix_ms > 900000)) {
    s.view.events.erase(s.view.events.begin());
  }
}
bool Numeric(std::string_view value, double max = 1e9) {
  double n;
  return value.size() < 30 && base::StringToDouble(value, &n) &&
         std::isfinite(n) && n >= 0 && n <= max;
}
constexpr std::string_view kVideoDeltas[] = {
    "encoder_inputs",      "encoder_changes",   "extrapolated_frames",
    "sample_ms",          "encoded_bytes",     "encoded_frames",
    "key_frames",         "primary_bytes",     "retry_bytes",
    "nack_delta",         "pli_delta",         "available_bps",
    "pair_rtt_ms",        "h264_stop_arm_ms",  "h264_stop_input_ms",
    "source_previous_ms", "source_changed_ms", "source_quiet_ms",
    "rtp_packets_sent",   "rtp_send_delay_us",
    "h264_progress_key_bytes", "h264_reported_queue_bytes",
    "h264_input_queue_bytes", "h264_progress_age_ms", "h264_progress_candidate",
    "h264_history_key_bytes", "h264_qp46_bytes", "h264_history_used",
    "h264_first_delta_bytes", "h264_first_delta_qp"};
constexpr std::string_view kFeedbackNumbers[] = {
    "feedback_sequence", "feedback_stream",   "feedback_ms",
    "visible",           "quality",           "complete_frames",
    "decode_input",      "decoded_frames",    "painted_frames",
    "decode_us",         "paint_us",          "decode_errors",
    "no_output",         "decoder_fallbacks", "viewer_pli",
    "render_path",       "target_fps",        "scale_percent",
    "host_capture_us",   "host_scale_us",     "host_encode_us",
    "host_encoded_fps"};
constexpr std::string_view kAdaptationNumbers[] = {"adaptive_write",
                                                   "adaptive_epoch",
                                                   "hard_bps",
                                                   "proposed_bps",
                                                   "applied_bps",
                                                   "applied_ok",
                                                   "baseline_ms",
                                                   "excess_ms",
                                                   "retry_permille",
                                                   "moving",
                                                   "refined_frames",
                                                   "encoder_moving",
                                                   "capture_moving",
                                                   "initial_bps",
                                                   "h264_refine_allowed",
                                                   "h264_refine_skipped",
                                                   "h264_refine_sent",
                                                   "h264_refine_rejected",
                                                   "h264_refine_bytes",
                                                   "h264_budget_skipped",
                                                   "h264_budget_limited",
                                                   "h264_recheck_requested",
                                                   "h264_recheck_polled",
                                                   "h264_recheck_allowed"};
constexpr std::string_view kVideoNumbers[] = {
    "limit_bps",     "start_bps",    "limit_ok",        "sender_limit_bps",
    "sender_ok",     "sender_count", "sender_failures", "route_epoch",
    "encoder_epoch", "elapsed_ms",   "streams"};

bool FieldAllowed(std::string_view key, std::string_view value, bool peer) {
  if (key == "peer_age_ms") {
    return !peer && Numeric(value);
  }
  if (key.starts_with("peer_")) {
    if (peer) {
      return false;
    }
    return FieldAllowed(key.substr(5), value, true);
  }
  if (key == "adaptive_mode") {
    return !peer && (value == "observe" || value == "fixed" || value == "on");
  }
  if (key == "device_reason") {
    constexpr std::string_view reasons[] = {
        "waiting",  "mode",       "hidden", "idle",   "network",
        "recovery", "references", "host",   "decode", "paint",
        "spare",    "hold",       "restore", "low-rate"};
    return !peer && Contains(reasons, value);
  }
  if (Contains(kFeedbackNumbers, key)) {
    return !peer && Numeric(value, 4294967295.0);
  }
  if (key == "adapt_reason") {
    constexpr std::string_view reasons[] = {"missing", "idle",    "hold",
                                            "stable",  "raise",   "congested",
                                            "severe",  "cooldown"};
    return !peer && Contains(reasons, value);
  }
  if (key == "encoder_fallback_count" || key == "encoder_fallback_age_ms" ||
      key == "vea_fallback_count" || key == "vea_fallback_age_ms") {
    unsigned n;
    return (!peer || !key.starts_with("vea_")) &&
           base::StringToUint(value, &n) && base::NumberToString(n) == value;
  }
  if (key == "encoder_path") {
    return !peer && (value == "vea" || value == "native");
  }
  if (key == "vea_fallback") {
    return !peer && Contains(kReasons, value);
  }
  if (key == "encoder_request_bps") {
    return !peer && Numeric(value, 100000000);
  }
  if (Contains(kVideoDeltas, key) || Contains(kAdaptationNumbers, key) ||
      Contains(kVideoNumbers, key)) {
    return !peer && Numeric(value, 1e12);
  }
  if (key == "encoder_codec" || key == "decoder_codec") {
    return value == "AV1" || value == "H264" || value == "VP8" ||
           value == "VP9";
  }
  if (key == "encoder_backend" || key == "decoder_backend") {
    return Contains(kBackends, value);
  }
  if (key == "encoder_fallback" || key == "decoder_fallback") {
    return Contains(kReasons, value) || value == "hardware-error";
  }
  if (key == "renderer") {
    return value == "D3D11" || value == "Direct2D" || value == "GDI" ||
           value == "Metal" || value == "AppKit" || value == "OpenGL" ||
           value == "Cairo";
  }
  if (key == "requested_video_bps" || key == "adjusted_video_bps" ||
      key == "vt_average_bps")
    return Numeric(value, 1000000000);
  if (key == "desktop_w" || key == "desktop_h" || key == "viewer_w" ||
      key == "viewer_h" || key == "width" || key == "height") {
    return Numeric(value, 32768);
  }
  if (key == "receive_fps" || key == "paint_fps" || key == "encode_fps" ||
      key == "video_bps") {
    return Numeric(value);
  }
  if (key == "scale_ms" || key == "rtt_ms" || key == "capture_ms" ||
      key == "encode_ms") {
    return Numeric(value, 600000);
  }
  if (peer) {
    return false;
  }
  if (key == "ice_generation") {
    unsigned generation;
    return base::StringToUint(value, &generation) && generation > 0;
  }
  if (key == "ice_local" || key == "ice_remote" ||
      key == "ice_resolved_remote") {
    return value == "host" || value == "srflx" || value == "relay" ||
           (key != "ice_resolved_remote" && value == "prflx");
  }
  if (key == "route") {
    return value == "relay" || value == "direct";
  }
  if (key == "transport") {
    return value == "udp" || value == "tcp" || value == "tls";
  }
  return false;
}
// Filter again at both trust boundaries. Never archive the original IPC line.
std::string CleanVideoRecord(std::string_view json) {
  if (json.size() > kMaxWire)
    return {};
  auto input = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  if (!input || input->FindInt("schema") != 1)
    return {};
  Dict clean;
  clean.Set("schema", 1);
  for (auto [key, value] : *input) {
    if (!key.starts_with("peer_") && value.is_string() &&
        FieldAllowed(key, value.GetString(), false))
      clean.Set(key, value.GetString());
  }
  if (!clean.FindString("elapsed_ms") || !clean.FindString("route_epoch") ||
      !clean.FindString("encoder_epoch") || !clean.FindString("streams"))
    return {};
  return Json(clean);
}

std::string Number(double value) {
  return base::NumberToString(std::round(value * 10) / 10);
}
void ClearInterval(Store& s) {
  for (const auto& key : kVideoDeltas)
    s.view.fields.erase(std::string(key));
}

void ResetEncoder(Store& s) {
  s.encoded = {.generation = s.encoded.generation + 1};
  s.stop_input.reset();
  ResetSourceTiming();
  s.samples.clear();
  s.has_bytes = false;
  s.began = base::TimeTicks::Now();
  ClearInterval(s);
}

void AddSample(Store& s, Sample sample) {
  if (s.view.ended) {
    return;
  }
  if (sample.bytes) {
    s.has_bytes = true;
  }
  sample.at = base::TimeTicks::Now();
  s.samples.push_back(sample);
  while (!s.samples.empty() &&
         sample.at - s.samples.front().at > base::Seconds(5)) {
    s.samples.pop_front();
  }
  // The count is bounded even if a broken producer sends frames in a tight
  // loop.
  while (s.samples.size() > 4096) {
    s.samples.pop_front();
  }
}
// Periodic IPC and peer reports only need the current fields. Avoid copying
// up to 15 minutes of archived rows on the session thread.
Snapshot MetricsLocked(Store& s) {
  Snapshot copy;
  copy.host = s.view.host;
  copy.ended = s.view.ended;
  copy.has_session = s.view.has_session;
  copy.started_ms = s.view.started_ms;
  copy.captured_ms = s.view.captured_ms;
  copy.fields = s.view.fields;
  if (!s.imported && !copy.ended && !s.peer_reported.is_null()) {
    copy.fields["peer_age_ms"] =
        Number((base::TimeTicks::Now() - s.peer_reported).InMillisecondsF());
  }
  if (!copy.ended) {
    copy.captured_ms = Now();
  }
  if (!s.imported && !copy.ended && copy.has_session) {
    const auto now = base::TimeTicks::Now();
    auto fallback = [&](std::string prefix, const Fallback& record) {
      if (record.count) {
        copy.fields[prefix + "_count"] = base::NumberToString(record.count);
        copy.fields[prefix + "_age_ms"] =
            base::NumberToString((now - record.at).InMilliseconds());
      }
    };
    fallback("encoder_fallback", s.perf.encoder);
    fallback("vea_fallback", s.perf.vea);
    double seconds = std::clamp((now - s.began).InSecondsF(), 0.001, 5.0);
    double received = 0, painted = 0, encoded = 0, bytes = 0;
    for (const auto& sample : s.samples) {
      if (now - sample.at <= base::Seconds(5)) {
        received += sample.receive;
        painted += sample.paint;
        encoded += sample.encode;
        bytes += sample.bytes;
      }
    }
    if (copy.fields.contains("width")) {
      copy.fields[copy.host ? "encode_fps" : "receive_fps"] =
          Number((copy.host ? encoded : received) / seconds);
      if (!copy.host && s.has_painted) {
        copy.fields["paint_fps"] = Number(painted / seconds);
      }
      if (s.has_bytes) {
        copy.fields["video_bps"] = Number(bytes * 8 / seconds);
      }
    }
  }
  return copy;
}
Snapshot Metrics() {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  return MetricsLocked(s);
}

constexpr std::string_view kContext[] = {"route",
                                         "transport",
                                         "ice_generation",
                                         "width",
                                         "height",
                                         "renderer",
                                         "encoder_codec",
                                         "encoder_backend",
                                         "encoder_path",
                                         "encoder_fallback",
                                         "encoder_fallback_count",
                                         "encoder_fallback_age_ms",
                                         "vea_fallback",
                                         "vea_fallback_count",
                                         "vea_fallback_age_ms",
                                         "encoder_request_bps",
                                         "decoder_codec",
                                         "decoder_backend",
                                         "decoder_fallback",
                                         "peer_encoder_codec",
                                         "peer_encoder_backend",
                                         "peer_encoder_fallback",
                                         "peer_encoder_fallback_count",
                                         "peer_encoder_fallback_age_ms",
                                         "peer_age_ms",
                                         "rtt_ms",
                                         "capture_ms",
                                         "encode_ms",
                                         "video_bps"};
constexpr std::string_view kInputNames[] = {"key", "click", "wheel", "move"};
static_assert(std::size(kInputNames) == static_cast<size_t>(InputKind::kCount));

bool PerformanceNumber(std::string_view key, bool host) {
  if (key == "interval_ms" || key == "elapsed_ms") {
    return true;
  }
  if (host) {
    return key == "encoded";
  }
  constexpr std::string_view frames[] = {
      "received",           "painted",
      "receive_gap_ms",     "paint_gap_ms",
      "paint_wait_ms",      "render_max_ms",
      "paint_stalls",       "receive_age_ms",
      "paint_age_ms",       "key_queue_max_ms",
      "mouse_queue_max_ms", "host_capture_wait_max_ms"};
  if (Contains(frames, key)) {
    return true;
  }
  auto split = key.find('_');
  if (split == std::string_view::npos ||
      !Contains(kInputNames, key.substr(0, split))) {
    return false;
  }
  constexpr std::string_view stats[] = {"sent", "echoed", "matched", "avg_ms",
                                        "max_ms"};
  return Contains(stats, key.substr(split + 1));
}

// Never forward arbitrary launcher IPC to the archive. The timestamps used
// for matching individual inputs do not appear in this schema.
std::string CleanPerformance(std::string_view json, bool host) {
  if (json.size() > kMaxWire - kPerformancePrefix.size()) {
    return {};
  }
  auto row = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  if (!row || row->FindInt("schema") != 1 || row->FindBool("host") != host ||
      row->FindInt("interval_ms").value_or(0) <= 0 ||
      row->FindInt("elapsed_ms").value_or(0) < *row->FindInt("interval_ms") ||
      !row->FindInt(host ? "encoded" : "received")) {
    return {};
  }
  for (auto [key, value] : *row) {
    if (key == "schema" || key == "host") {
      continue;
    }
    if (value.is_int() && value.GetInt() >= 0 && PerformanceNumber(key, host)) {
      continue;
    }
    if (value.is_string() && Contains(kContext, key) &&
        FieldAllowed(key, value.GetString(), false)) {
      continue;
    }
    return {};
  }
  return Json(*row);
}

std::string PerformanceRow(const Performance& perf,
                           const Snapshot& view,
                           base::TimeTicks now) {
  const auto interval = (now - perf.interval).InMilliseconds();
  if (interval <= 0 || !view.has_session || view.ended ||
      (!view.fields.contains("width") &&
       !view.fields.contains("encoder_fallback") &&
       !view.fields.contains("vea_fallback") &&
       !view.fields.contains("peer_encoder_fallback"))) {
    return {};
  }
  Dict row;
  row.Set("schema", 1);
  row.Set("host", view.host);
  row.Set("elapsed_ms",
          base::saturated_cast<int>((now - perf.start).InMilliseconds()));
  row.Set("interval_ms", base::saturated_cast<int>(interval));
  for (const auto& [key, value] : view.fields) {
    if (Contains(kContext, key) && FieldAllowed(key, value, false)) {
      row.Set(key, value);
    }
  }
  if (view.host) {
    row.Set("encoded", perf.encoded);
  } else {
    const auto timing = perf.timing.Read(now);
    row.Set("received", timing.received);
    row.Set("painted", timing.painted);
    row.Set("receive_gap_ms", timing.receive_gap_ms);
    row.Set("paint_gap_ms", timing.paint_gap_ms);
    row.Set("paint_wait_ms", timing.paint_wait_ms);
    row.Set("render_max_ms", timing.render_max_ms);
    row.Set("paint_stalls", timing.paint_stalls);
    if (timing.key_queue_max_ms >= 0) {
      row.Set("key_queue_max_ms", timing.key_queue_max_ms);
    }
    if (timing.mouse_queue_max_ms >= 0) {
      row.Set("mouse_queue_max_ms", timing.mouse_queue_max_ms);
    }
    if (timing.host_capture_wait_max_ms >= 0) {
      row.Set("host_capture_wait_max_ms", timing.host_capture_wait_max_ms);
    }
    if (timing.receive_age_ms >= 0) {
      row.Set("receive_age_ms", timing.receive_age_ms);
    }
    if (timing.paint_age_ms >= 0) {
      row.Set("paint_age_ms", timing.paint_age_ms);
    }
    size_t i = 0;
    for (auto name : kInputNames) {
      const auto& input = timing.inputs.at(i++);
      const std::string key(name);
      row.Set(key + "_sent", input.sent);
      row.Set(key + "_echoed", input.echoed);
      row.Set(key + "_matched", input.matched);
      if (input.matched) {
        row.Set(key + "_avg_ms",
                static_cast<int>(input.total_ms / input.matched));
        row.Set(key + "_max_ms", input.max_ms);
      }
    }
  }
  auto json = Json(row);
  return json.size() + kPerformancePrefix.size() <= kMaxWire ? json
                                                             : std::string();
}

void AppendPerformance(Snapshot& view, double now, std::string json) {
  auto& rows = view.performance_samples;
  if (!json.empty()) {
    rows.push_back({now, std::move(json)});
  }
  while (!rows.empty() &&
         (rows.size() > kPerformanceSeconds ||
          now - rows.front().unix_ms > kPerformanceSeconds * 1000)) {
    rows.pop_front();
  }
}

Snapshot ReadLocked(Store& s) {
  auto view = MetricsLocked(s);
  view.events = s.view.events;
  view.video_samples = s.view.video_samples;
  view.performance_samples = s.view.performance_samples;
  // A live preview must neither consume nor reset the current interval.
  if (!view.ended) {
    AppendPerformance(
        view, view.captured_ms,
        s.imported ? std::string()
                   : PerformanceRow(s.perf, view, base::TimeTicks::Now()));
  }
  return view;
}
}  // namespace

void SetRole(bool host) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  s.view.host = host;
}
void Begin(bool host) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  s.ice_generation = 0;
  s.view = {};
  s.view.host = host;
  s.view.has_session = true;
  s.view.started_ms = Now();
  s.began = base::TimeTicks::Now();
  s.perf.start = s.perf.interval = s.began;
  s.perf.timing.ResetPath(s.began);
  s.perf.timing.Rotate(s.began);
  s.perf.encoder = s.perf.vea = {};
  s.perf.encoded = 0;
  s.peer_reported = {};
  s.encoded = {.generation = s.encoded.generation + 1};
  s.stop_input.reset();
  ResetSourceTiming();
  s.samples.clear();
  s.imported = false;
  s.sender_count = s.sender_failures = 0;
  s.has_painted = false;
  s.has_bytes = false;
  s.view.fields["state"] = "STARTING";
  EventLocked(s, "STARTING");
}
void End(bool success) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (!s.view.has_session || s.view.ended) {
    return;
  }
  s.view = ReadLocked(s);
  s.view.ended = true;
  s.perf.timing.ResetPath(base::TimeTicks::Now());
  s.view.captured_ms = Now();
  EventLocked(s, success ? "PROCESS_EXIT" : "PROCESS_ERROR");
}
void Observe(std::string_view line) {
  if (line.size() > 4096 || line.starts_with("DIAG ") ||
      line.starts_with(kPerformancePrefix)) {
    return;
  }
  auto tokens = base::SplitStringPiece(line, " ", base::TRIM_WHITESPACE,
                                       base::SPLIT_WANT_NONEMPTY);
  if (tokens.empty() || !Contains(kEvents, tokens[0])) {
    return;
  }
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  const auto name = tokens[0];
  std::map<std::string, std::string> values;
  for (auto token : tokens) {
    size_t eq = token.find('=');
    if (eq != std::string_view::npos) {
      values.emplace(token.substr(0, eq), token.substr(eq + 1));
    }
  }
  if (name == "ICE_RESOLVED") {
    auto& fields = s.view.fields;
    if (!s.ice_generation ||
        values["generation"] != base::NumberToString(s.ice_generation) ||
        !fields.contains("ice_remote") || fields.at("ice_remote") != "prflx" ||
        fields.contains("ice_resolved_remote") ||
        !FieldAllowed("ice_resolved_remote", values["remote"], false)) {
      return;
    }
    // A metadata correction is not a new pair. Preserve the original
    // candidate and the active frame window, including the last serial.
    fields["ice_resolved_remote"] = values["remote"];
    if (values["remote"] == "relay") {
      fields["route"] = "relay";
    }
    EventLocked(s, name);
    return;
  }
  EventLocked(s, name);
  if (!name.starts_with("VIDEO_") && name != "ICE_SELECTED" &&
      !name.starts_with("AUDIO_") && name != "REVOKED") {
    s.view.fields["state"] = std::string(name);
  }
  if (name == "VIDEO_LIMIT" || name == "VIDEO_SENDER_LIMIT") {
    unsigned maximum;
    if (!base::StringToUint(values["max"], &maximum) || maximum > 100000000 ||
        (values["ok"] != "0" && values["ok"] != "1"))
      return;
    auto& fields = s.view.fields;
    if (name == "VIDEO_LIMIT") {
      fields["limit_bps"] = base::NumberToString(maximum);
      fields["limit_ok"] = values["ok"];
      s.sender_count = s.sender_failures = 0;
      fields.erase("start_bps");
      if (Numeric(values["start"], maximum))
        fields["start_bps"] = values["start"];
      fields.erase("sender_limit_bps");
      fields.erase("sender_ok");
      fields["sender_count"] = "0";
      fields["sender_failures"] = "0";
    } else {
      fields["sender_limit_bps"] = base::NumberToString(maximum);
      fields["sender_ok"] = values["ok"];
      ++s.sender_count;
      s.sender_failures += values["ok"] == "0";
      fields["sender_count"] = base::NumberToString(s.sender_count);
      fields["sender_failures"] = base::NumberToString(s.sender_failures);
    }
    return;
  }
  if (name == "VIDEO_VEA_FALLBACK" || name == "VIDEO_ENCODER_FALLBACK") {
    ResetEncoder(s);
    auto& fallback = name == "VIDEO_VEA_FALLBACK" ? s.perf.vea : s.perf.encoder;
    ++fallback.count;
    fallback.at = base::TimeTicks::Now();
    for (const char* key :
         {"encoder_path", "encoder_backend", "encoder_request_bps",
          "vt_average_bps", "video_bps", "encode_fps"})
      s.view.fields.erase(key);
    if (name == "VIDEO_VEA_FALLBACK") {
      s.view.fields["vea_fallback"] = Contains(kReasons, values["reason"])
                                          ? values["reason"]
                                          : "hardware-error";
      return;
    }
  }
  if (name == "VIDEO_ENCODER_PATH" &&
      FieldAllowed("encoder_path", values["path"], false)) {
    s.view.fields["encoder_path"] = values["path"];
  }
  if (name == "ICE_SELECTED") {
    ClearInterval(s);
    if (FieldAllowed("ice_local", values["local"], false) &&
        FieldAllowed("ice_remote", values["remote"], false)) {
      s.view.fields["ice_generation"] = base::NumberToString(++s.ice_generation);
      s.view.fields["ice_local"] = values["local"];
      s.view.fields["ice_remote"] = values["remote"];
      s.view.fields.erase("ice_resolved_remote");
      if (!s.view.host) {
        // Keep the last serial so repainting the old texture cannot count
        // as the first new frame after ICE selects a different pair.
        s.perf.timing.ResetPath(base::TimeTicks::Now());
        s.samples.clear();
        s.has_bytes = false;
      }
      s.view.fields["route"] =
          values["local"] == "relay" || values["remote"] == "relay" ? "relay"
                                                                    : "direct";
    }
    if (FieldAllowed("transport", values["transport"], false)) {
      s.view.fields["transport"] = values["transport"];
    }
  } else if (name.starts_with("VIDEO_ENCODER") ||
             name.starts_with("VIDEO_DECODER")) {
    std::string prefix =
        name.starts_with("VIDEO_ENCODER") ? "encoder_" : "decoder_";
    for (const char* key : {"codec", "backend"}) {
      if (FieldAllowed(prefix + key, values[key], false)) {
        s.view.fields[prefix + key] = values[key];
      }
    }
    if (name.ends_with("_FALLBACK")) {
      s.view.fields[prefix + "fallback"] = Contains(kReasons, values["reason"])
                                               ? values["reason"]
                                               : "hardware-error";
    }
  }
}
Snapshot Read() {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  return ReadLocked(s);
}
std::string WireSnapshot() {
  Dict d;
  d.Set("schema", 1);
  for (const auto& [key, value] : Metrics().fields) {
    if (FieldAllowed(key, value, false)) {
      d.Set(key, value);
    }
  }
  std::string result = "DIAG " + Json(d);
  return result.size() <= kMaxWire ? result : std::string();
}
std::string TakePerformanceSample() {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (!s.view.has_session || s.view.ended || s.imported) {
    return {};
  }
  const auto now = base::TimeTicks::Now();
  if (now - s.perf.interval < base::Milliseconds(1)) {
    return {};
  }
  auto view = MetricsLocked(s);
  auto row = PerformanceRow(s.perf, view, now);
  s.perf.interval = now;
  s.perf.timing.Rotate(now);
  s.perf.encoded = 0;
  if (row.empty()) {
    return {};
  }
  AppendPerformance(s.view, view.captured_ms, row);
  return std::string(kPerformancePrefix) + row;
}
bool Import(std::string_view line) {
  if (line.starts_with(kPerformancePrefix)) {
    auto& s = Get();
    base::AutoLock lock(s.lock);
    if (!s.view.has_session || s.view.ended) {
      return false;
    }
    auto row =
        CleanPerformance(line.substr(kPerformancePrefix.size()), s.view.host);
    if (row.empty()) {
      return false;
    }
    AppendPerformance(s.view, Now(), std::move(row));
    s.imported = true;
    return true;
  }
  if (line.starts_with(kVideoPrefix)) {
    auto json = CleanVideoRecord(line.substr(kVideoPrefix.size()));
    auto& s = Get();
    base::AutoLock lock(s.lock);
    if (json.empty() || !s.view.host || !s.view.has_session || s.view.ended)
      return false;
    const double now = Now();
    auto& history = s.view.video_samples;
    history.push_back({now, std::move(json)});
    while (history.size() > kMaxVideoSamples ||
           now - history.front().unix_ms > 900000)
      history.pop_front();
    return true;
  }
  if (!line.starts_with("DIAG ") || line.size() > kMaxWire) {
    return false;
  }
  auto d = base::JSONReader::ReadDict(line.substr(5), base::JSON_PARSE_RFC);
  if (!d || d->FindInt("schema") != 1) {
    return false;
  }
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return false;
  }
  // Snapshots replace optional metrics. A fallback must also clear the
  // launcher's last VEA request and the previous route's byte counters.
  std::erase_if(s.view.fields, [](const auto& item) {
    return FieldAllowed(item.first, item.second, false);
  });
  for (auto [key, value] : *d) {
    if (value.is_string() && FieldAllowed(key, value.GetString(), false)) {
      s.view.fields[key] = value.GetString();
    }
  }
  s.imported = true;
  return true;
}
std::string PeerSnapshot() {
  Dict d;
  d.Set("schema", 1);
  for (const auto& [key, value] : Metrics().fields) {
    if (FieldAllowed(key, value, true)) {
      d.Set(key, value);
    }
  }
  return Json(d);
}
bool ImportPeer(std::string_view message) {
  if (message.size() > 2048) {
    return false;
  }
  auto d = base::JSONReader::ReadDict(message, base::JSON_PARSE_RFC);
  if (!d || d->FindInt("schema") != 1) {
    return false;
  }
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return false;
  }
  s.peer_reported = base::TimeTicks::Now();
  std::erase_if(s.view.fields, [](const auto& item) {
    return item.first.starts_with("peer_");
  });
  for (auto [key, value] : *d) {
    if (value.is_string() && FieldAllowed(key, value.GetString(), true)) {
      s.view.fields["peer_" + key] = value.GetString();
    }
  }
  return true;
}
void VideoViewportSample(int desktop_w,
                         int desktop_h,
                         int viewer_w,
                         int viewer_h,
                         double scale_ms) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  s.view.fields["scale_ms"] = Number(scale_ms);
  for (auto [key, value] : {std::pair("desktop_w", desktop_w),
                            {"desktop_h", desktop_h},
                            {"viewer_w", viewer_w},
                            {"viewer_h", viewer_h}}) {
    s.view.fields[key] = base::NumberToString(value);
  }
}

void WebrtcVideoRate(uint32_t target_bps, uint32_t adjusted_bps) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  s.view.fields["requested_video_bps"] = base::NumberToString(target_bps);
  s.view.fields["adjusted_video_bps"] = base::NumberToString(adjusted_bps);
}
void VideoToolboxRate(int applied_bps) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  if (applied_bps > 0) {
    s.view.fields["vt_average_bps"] = base::NumberToString(applied_bps);
  } else {
    s.view.fields.erase("vt_average_bps");
  }
}

void InputQueueDelay(bool keyboard, uint32_t ms) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.has_session && !s.view.ended && !s.view.host && !s.imported) {
    s.perf.timing.QueueDelay(keyboard, ms);
  }
}
void InputSent(InputKind kind, base::TimeTicks sent) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.has_session && !s.view.ended && !s.view.host && !s.imported) {
    s.perf.timing.Sent(kind, sent);
  }
}
void InputEcho(base::TimeTicks sent,
               base::TimeTicks draw_start,
               base::TimeTicks draw_done,
               base::TimeDelta capture_wait) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.has_session && !s.view.ended && !s.view.host && !s.imported) {
    s.perf.timing.Echo(sent, draw_start, draw_done, capture_wait,
                       base::TimeTicks::Now());
  }
}
void ReceivedFrame(int w, int h, uint64_t serial) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  if (w <= 0 || h <= 0 || w > 32768 || h > 32768) {
    return;
  }
  s.view.fields["width"] = base::NumberToString(w);
  s.view.fields["height"] = base::NumberToString(h);
  if (serial && s.view.has_session && !s.view.host && !s.imported) {
    s.perf.timing.Received(serial, base::TimeTicks::Now());
  }
  AddSample(s, {.at = {}, .receive = 1});
}
void PaintedFrame(std::string_view renderer, uint64_t serial) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  if (FieldAllowed("renderer", renderer, false)) {
    s.view.fields["renderer"] = renderer;
  }
  if (s.has_painted && s.painted == serial) {
    return;
  }
  s.has_painted = true;
  s.painted = serial;
  if (s.view.has_session && !s.view.host && !s.imported) {
    s.perf.timing.Painted(serial, base::TimeTicks::Now());
  }
  AddSample(s, {.at = {}, .paint = 1});
}
void EncoderRequest(int bps) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (!s.view.ended && bps > 0 && bps <= 100000000)
    s.view.fields["encoder_request_bps"] = base::NumberToString(bps);
}

EncodedTotals ReadEncodedTotals() {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  return s.encoded;
}

void ResetSourceTiming() {
  auto& s = Get();
  base::AutoLock lock(s.capture_lock);
  s.source = {};
}

void SourceCapture(int64_t capture_ms, bool changed) {
  auto& s = Get();
  base::AutoLock lock(s.capture_lock);
  auto& t = s.source;
  if (capture_ms <= t.last_ms || capture_ms - t.last_ms > kMaxCaptureGapMs) {
    t = {};
  }
  if (changed) {
    t.previous_ms = t.last_ms;
    t.changed_ms = capture_ms;
    t.quiet_ms = 0;
  } else if (t.changed_ms && !t.quiet_ms) {
    t.quiet_ms = capture_ms;
  }
  t.last_ms = capture_ms;
}

void H264StopInput(int64_t arm_ms, int64_t input_ms) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.host && s.view.has_session && !s.view.ended) {
    base::AutoLock capture_lock(s.capture_lock);
    s.stop_input = Store::StopInput{arm_ms, input_ms, s.source};
  }
}

std::string RecordVideoInterval(const VideoReading& reading,
                                const std::optional<VideoInterval>& interval,
                                base::TimeTicks sampler_start,
                                const H264Observation::Sample& shadow) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (!s.view.host || !s.view.has_session || s.view.ended ||
      reading.encoded.generation != s.encoded.generation)
    return {};
  ClearInterval(s);
  auto& fields = s.view.fields;
  fields["elapsed_ms"] = base::NumberToString(reading.time_ms);
  // Emit the pair only once and only relative to the stats sampler. A new
  // input can race the report and belongs to a later interval in that case.
  const auto start_ms = sampler_start.since_origin().InMilliseconds();
  if (s.stop_input && s.stop_input->input_ms - start_ms <= reading.time_ms) {
    const auto [arm, input, source] = *s.stop_input;
    s.stop_input.reset();
    if (!sampler_start.is_null() && arm >= start_ms && input >= arm &&
        input - arm < kStopKeyLifetimeMs) {
      fields["h264_stop_arm_ms"] = base::NumberToString(arm - start_ms);
      fields["h264_stop_input_ms"] = base::NumberToString(input - start_ms);
      // A new change after arming, a stalled stream or old capture history
      // cannot date this stop. Keep the independent request timing.
      if (reading.streams.size() == 1 && source.previous_ms > 0 &&
          source.previous_ms >= start_ms && source.quiet_ms &&
          source.quiet_ms <= arm && arm - source.changed_ms <= 5000 &&
          source.last_ms <= input &&
          input - source.last_ms <= kMaxCaptureGapMs) {
        fields["source_previous_ms"] =
            base::NumberToString(source.previous_ms - start_ms);
        fields["source_changed_ms"] =
            base::NumberToString(source.changed_ms - start_ms);
        fields["source_quiet_ms"] =
            base::NumberToString(source.quiet_ms - start_ms);
      }
    }
  }
  if (shadow.progress) {
    const auto& p = *shadow.progress;
    fields["h264_progress_key_bytes"] = base::NumberToString(p.key_bytes);
    fields["h264_reported_queue_bytes"] = base::NumberToString(p.reported_queue);
    fields["h264_input_queue_bytes"] = base::NumberToString(p.input_queue);
    fields["h264_progress_age_ms"] = base::NumberToString(p.age_ms);
    fields["h264_progress_candidate"] = p.candidate ? "1" : "0";
  }
  if (shadow.estimate) {
    const auto& e = *shadow.estimate;
    fields["h264_history_key_bytes"] = base::NumberToString(e.key_bytes);
    fields["h264_qp46_bytes"] = base::NumberToString(e.qp46_bytes);
    fields["h264_history_used"] = e.history ? "1" : "0";
    if (e.actual_bytes) {
      fields["h264_first_delta_bytes"] = base::NumberToString(e.actual_bytes);
      fields["h264_first_delta_qp"] = base::NumberToString(e.actual_qp);
    }
  }
  fields["encoder_epoch"] = base::NumberToString(reading.encoded.generation);
  fields["route_epoch"] = base::NumberToString(reading.route);
  fields["streams"] = base::NumberToString(reading.streams.size());
  // The wrapper counts real inputs separately from timer repeats, even
  // without adaptive feedback. Difference only within a continuous epoch.
  fields["encoder_inputs"] = base::NumberToString(video_input_frames.load());
  fields["encoder_changes"] = base::NumberToString(video_motion_frames.load());
  fields["extrapolated_frames"] = base::NumberToString(extrapolated_frames.load());
  if (interval) {
    fields["sample_ms"] = base::NumberToString(interval->duration_ms);
    fields["encoded_bytes"] = base::NumberToString(interval->encoded_bytes);
    fields["encoded_frames"] = base::NumberToString(interval->frames);
    fields["key_frames"] = base::NumberToString(interval->keys);
    fields["primary_bytes"] = base::NumberToString(interval->primary_bytes);
    fields["retry_bytes"] = base::NumberToString(interval->retry_bytes);
    if (interval->timing) {
      fields["rtp_packets_sent"] =
          base::NumberToString(interval->timing->packets);
      fields["rtp_send_delay_us"] =
          base::NumberToString(interval->timing->delay_us);
    }
    fields["nack_delta"] = base::NumberToString(interval->nack);
    fields["pli_delta"] = base::NumberToString(interval->pli);
  }
  if (reading.available_bps)
    fields["available_bps"] = base::NumberToString(*reading.available_bps);
  if (reading.rtt_ms)
    fields["pair_rtt_ms"] = base::NumberToString(*reading.rtt_ms);

  Dict sample;
  sample.Set("schema", 1);
  for (const auto& [key, value] : fields) {
    if (!key.starts_with("peer_") && FieldAllowed(key, value, false))
      sample.Set(key, value);
  }
  return "VIDEO_SAMPLE " + Json(sample);
}

void EncodedFrame(size_t bytes,
                  int w,
                  int h,
                  bool key_frame,
                  bool stream_changed) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  if (!bytes || bytes > kMaxArchive || w <= 0 || h <= 0 || w > 32768 ||
      h > 32768) {
    return;
  }
  const auto width = base::NumberToString(w);
  const auto height = base::NumberToString(h);
  if (s.encoded.frames && stream_changed)
    ResetEncoder(s);
  s.view.fields["width"] = width;
  s.view.fields["height"] = height;
  ++s.perf.encoded;
  ++s.encoded.frames;
  s.encoded.keys += key_frame;
  s.encoded.bytes += bytes;
  AddSample(s, {.at = {}, .encode = 1, .bytes = bytes});
}
void ClearAdaptation() {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  s.stop_input.reset();
  ResetSourceTiming();
  for (auto key : kAdaptationNumbers) {
    s.view.fields.erase(std::string(key));
  }
  s.view.fields.erase("adapt_reason");
  s.view.fields.erase("adaptive_mode");
}

void ClearFeedback() {
  ResetSourceTiming();
  auto& s = Get();
  base::AutoLock lock(s.lock);
  for (auto key : kFeedbackNumbers) {
    s.view.fields.erase(std::string(key));
  }
  s.view.fields.erase("device_reason");
}

void DeviceFeedback(const VideoFeedback& v,
                    const VideoTuning& tuning,
                    std::string_view reason,
                    const HostLoad& load) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  auto& f = s.view.fields;
  f["device_reason"] = reason;
  f["feedback_sequence"] = base::NumberToString(v.sequence);
  f["feedback_stream"] = base::NumberToString(v.stream);
  f["feedback_ms"] = base::NumberToString(v.duration_ms);
  f["visible"] = base::NumberToString(int(v.visible));
  f["quality"] = base::NumberToString(static_cast<unsigned>(v.quality));
  f["complete_frames"] = base::NumberToString(v.complete);
  f["decode_input"] = base::NumberToString(v.submitted);
  f["decoded_frames"] = base::NumberToString(v.decoded);
  f["painted_frames"] = base::NumberToString(v.painted);
  f["decode_us"] = base::NumberToString(v.decode_us);
  f["paint_us"] = base::NumberToString(v.paint_us);
  f["decode_errors"] = base::NumberToString(v.errors);
  f["no_output"] = base::NumberToString(v.no_output);
  f["decoder_fallbacks"] = base::NumberToString(v.fallbacks);
  f["viewer_pli"] = base::NumberToString(v.pli);
  f["render_path"] = base::NumberToString(v.renderer);
  f["target_fps"] = base::NumberToString(tuning.fps);
  f["scale_percent"] = base::NumberToString(tuning.scale_percent);
  f["host_capture_us"] = base::NumberToString(load.capture_us);
  f["host_scale_us"] = base::NumberToString(load.scale_us);
  f["host_encode_us"] = base::NumberToString(load.encode_us);
  f["host_encoded_fps"] =
      base::NumberToString(static_cast<int>(load.encoded_fps + 0.5));
}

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
                uint64_t refined) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  auto& f = s.view.fields;
  f["adapt_reason"] = reason;
  f["adaptive_mode"] = mode;
  f["adaptive_write"] = mode == "on" ? "1" : "0";
  f["adaptive_epoch"] = base::NumberToString(epoch);
  f["hard_bps"] = base::NumberToString(hard);
  f["initial_bps"] = base::NumberToString(initial_bps);
  f["proposed_bps"] = base::NumberToString(proposed);
  f["applied_bps"] = base::NumberToString(applied);
  f["applied_ok"] = base::NumberToString(int(ok));
  f["baseline_ms"] = base::NumberToString(baseline);
  f["excess_ms"] = base::NumberToString(excess);
  f["retry_permille"] = base::NumberToString(retry);
  f["moving"] = base::NumberToString(int(encoder_moving || capture_moving));
  f["encoder_moving"] = base::NumberToString(int(encoder_moving));
  f["capture_moving"] = base::NumberToString(int(capture_moving));
  f["refined_frames"] = base::NumberToString(refined);
  f["h264_refine_allowed"] = allow_h264_refinement.load() ? "1" : "0";
  f["h264_refine_skipped"] = base::NumberToString(h264_refine_skipped.load());
  f["h264_refine_sent"] = base::NumberToString(h264_refine_sent.load());
  f["h264_refine_bytes"] = base::NumberToString(h264_refine_bytes.load());
  f["h264_budget_skipped"] = base::NumberToString(h264_budget_skipped.load());
  f["h264_budget_limited"] = base::NumberToString(h264_budget_limited.load());
  f["h264_recheck_requested"] = base::NumberToString(h264_recheck_requested.load());
  f["h264_recheck_polled"] = base::NumberToString(h264_recheck_polled.load());
  f["h264_recheck_allowed"] = base::NumberToString(h264_recheck_allowed.load());
  f["h264_refine_rejected"] = base::NumberToString(h264_refine_rejected.load());
}

void VideoTiming(int bytes, double rtt, double capture, double encode) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  for (auto [key, value] : {std::pair("rtt_ms", rtt),
                            {"capture_ms", capture},
                            {"encode_ms", encode}}) {
    if (std::isfinite(value) && value >= 0 && value < 600000) {
      s.view.fields[key] = Number(value);
    }
  }
  if (bytes > 0 && bytes < static_cast<int>(kMaxArchive)) {
    AddSample(s, {.at = {}, .bytes = static_cast<size_t>(bytes)});
  }
}
std::string VersionInfo(bool host) {
  return std::string("wRemoteDesktop v" WRD_DISPLAY_VERSION) + "\n" +
         (host ? "Host" : "Viewer") + " | " +
         base::SysInfo::OperatingSystemName() + " " +
         base::SysInfo::OperatingSystemVersion() + " | " + Architecture();
}
Bundle MakeBundle(const Snapshot& snapshot, bool session, bool events) {
  Bundle bundle;
  Dict manifest;
  manifest.Set("schema", 1);
  manifest.Set("captured_unix_ms", snapshot.captured_ms);
  manifest.Set("window_minutes", 15);
  manifest.Set("contains_raw_logs", false);
  bundle.files["manifest.json"] = Json(manifest);
  Dict system;
  system.Set("version", WRD_DISPLAY_VERSION);
  system.Set("role", snapshot.host ? "Host" : "Viewer");
  system.Set("os", base::SysInfo::OperatingSystemName());
  system.Set("os_version", base::SysInfo::OperatingSystemVersion());
  system.Set("architecture", Architecture());
  system.Set("os_architecture", base::SysInfo::OperatingSystemArchitecture());
  bundle.files["system.json"] = Json(system);
  if (session && snapshot.has_session) {
    Dict d;
    d.Set("started_unix_ms", snapshot.started_ms);
    d.Set("ended", snapshot.ended);
    for (const auto& [key, value] : snapshot.fields) {
      if (FieldAllowed(key, value, false) ||
          (key == "state" && Contains(kEvents, value))) {
        d.Set(key, value);
      }
    }
    bundle.files["session.json"] = Json(d);
    std::string performance;
    const auto& rows = snapshot.performance_samples;
    size_t first = rows.size() > kPerformanceSeconds
                       ? rows.size() - kPerformanceSeconds
                       : 0;
    for (size_t i = first; i < rows.size(); ++i) {
      const double age = snapshot.captured_ms - rows[i].unix_ms;
      if (!std::isfinite(age) || age < 0 || age > kPerformanceSeconds * 1000) {
        continue;
      }
      auto json = CleanPerformance(rows[i].json, snapshot.host);
      if (!json.empty()) {
        performance += json + "\n";
      }
    }
    if (!performance.empty()) {
      bundle.files["performance.jsonl"] = std::move(performance);
    }
  }
  if (events) {
    std::string lines;
    size_t begin = snapshot.events.size() > kMaxEvents
                       ? snapshot.events.size() - kMaxEvents
                       : 0;
    for (size_t i = begin; i < snapshot.events.size(); ++i) {
      const auto& event = snapshot.events[i];
      if (!Contains(kEvents, event.name) || !std::isfinite(event.unix_ms) ||
          snapshot.captured_ms - event.unix_ms > 900000) {
        continue;
      }
      Dict d;
      d.Set("unix_ms", event.unix_ms);
      d.Set("event", event.name);
      lines += Json(d) + "\n";
    }
    bundle.files["events.jsonl"] = std::move(lines);
    if (session && snapshot.host && snapshot.has_session) {
      std::string samples;
      const auto& history = snapshot.video_samples;
      size_t first = history.size() > kMaxVideoSamples
                         ? history.size() - kMaxVideoSamples
                         : 0;
      for (size_t i = first; i < history.size(); ++i) {
        const auto& item = history[i];
        const double age = snapshot.captured_ms - item.unix_ms;
        if (!std::isfinite(age) || age < 0 || age > 900000)
          continue;
        auto json = CleanVideoRecord(item.json);
        if (!json.empty())
          samples += json + "\n";
      }
      if (!samples.empty())
        bundle.files["video_samples.jsonl"] = std::move(samples);
    }
  }
  return bundle;
}
std::string Bundle::Preview() const {
  std::string text;
  for (const auto& [name, content] : files) {
    text += name + "\n" + content + "\n\n";
  }
  return text;
}
bool SaveZip(const Bundle& bundle, const base::FilePath& destination) {
  size_t bytes = 0;
  base::ScopedTempDir source;
  if (!source.CreateUniqueTempDir()) {
    return false;
  }
  for (const auto& [name, content] : bundle.files) {
    if (name != "manifest.json" && name != "system.json" &&
        name != "session.json" && name != "events.jsonl" &&
        name != "video_samples.jsonl" && name != "performance.jsonl" &&
        name != "LICENSE" && name != "THIRD_PARTY_NOTICES.txt" &&
        name != "RUST_LIBRARY_NOTICES.html") {
      return false;
    }
    bytes += content.size();
    if (bytes > kMaxArchive) {
      return false;
    }
    if (!base::WriteFile(source.GetPath().AppendASCII(name), content)) {
      return false;
    }
  }
  base::FilePath temporary;
  if (!base::CreateTemporaryFileInDir(destination.DirName(), &temporary)) {
    return false;
  }
  zip::ZipParams params;
  params.src_dir = source.GetPath();
  params.dest_file = temporary;
  bool ok =
      zip::Zip(params) && base::ReplaceFile(temporary, destination, nullptr);
  if (!ok) {
    base::DeleteFile(temporary);
  }
  return ok;
}
}  // namespace remote_desktop::diagnostics
