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
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/system/sys_info.h"
#include "base/values.h"
#include "build/build_config.h"
#include "third_party/zlib/google/zip.h"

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
                                        "VIDEO_ENCODER_FALLBACK",
                                        "VIDEO_DECODER",
                                        "VIDEO_DECODER_FALLBACK",
                                        "ICE_SELECTED",
                                        "REVOKED"};
constexpr std::string_view kBackends[] = {"libaom",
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
struct Store {
  base::Lock lock;
  Snapshot view;
  std::deque<Sample> samples;
  base::TimeTicks began;
  base::TimeTicks peer_reported;
  uint64_t painted = 0;
  bool has_painted = false;
  bool imported = false;
  bool has_bytes = false;
};
Store& Get() {
  static base::NoDestructor<Store> store;
  return *store;
}
void EventLocked(Store& s, std::string_view name) {
  const double now = Now();
  // Repeated backend/route messages must not evict useful lifecycle history.
  if (!s.view.events.empty() && s.view.events.back().name == name &&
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
    return value == "Direct2D" || value == "GDI" || value == "Metal" ||
           value == "AppKit" || value == "OpenGL" || value == "Cairo";
  }
  if (key == "width" || key == "height") {
    return Numeric(value, 32768);
  }
  if (key == "receive_fps" || key == "paint_fps" || key == "encode_fps" ||
      key == "video_bps") {
    return Numeric(value);
  }
  if (key == "rtt_ms" || key == "capture_ms" || key == "encode_ms") {
    return Numeric(value, 600000);
  }
  if (peer) {
    return false;
  }
  if (key == "route") {
    return value == "relay" || value == "direct";
  }
  if (key == "transport") {
    return value == "udp" || value == "tcp" || value == "tls";
  }
  return false;
}
std::string Number(double value) {
  return base::NumberToString(std::round(value * 10) / 10);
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
Snapshot ReadLocked(Store& s) {
  Snapshot copy = s.view;
  if (!s.imported && !copy.ended && !s.peer_reported.is_null()) {
    copy.fields["peer_age_ms"] =
        Number((base::TimeTicks::Now() - s.peer_reported).InMillisecondsF());
  }
  if (!copy.ended) {
    copy.captured_ms = Now();
  }
  if (!s.imported && !copy.ended && copy.has_session) {
    const auto now = base::TimeTicks::Now();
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
}  // namespace

void SetRole(bool host) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  s.view.host = host;
}
void Begin(bool host) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  s.view = {};
  s.view.host = host;
  s.view.has_session = true;
  s.view.started_ms = Now();
  s.began = base::TimeTicks::Now();
  s.peer_reported = {};
  s.samples.clear();
  s.imported = false;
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
  s.view.captured_ms = Now();
  EventLocked(s, success ? "PROCESS_EXIT" : "PROCESS_ERROR");
}
void Observe(std::string_view line) {
  if (line.size() > 4096 || line.starts_with("DIAG ")) {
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
  EventLocked(s, name);
  if (!name.starts_with("VIDEO_") && name != "ICE_SELECTED" &&
      !name.starts_with("AUDIO_") && name != "REVOKED") {
    s.view.fields["state"] = std::string(name);
  }
  std::map<std::string, std::string> values;
  for (auto token : tokens) {
    size_t eq = token.find('=');
    if (eq != std::string_view::npos) {
      values.emplace(token.substr(0, eq), token.substr(eq + 1));
    }
  }
  if (name == "ICE_SELECTED") {
    if ((values["local"] == "host" || values["local"] == "srflx" ||
         values["local"] == "relay" || values["local"] == "prflx") &&
        (values["remote"] == "host" || values["remote"] == "srflx" ||
         values["remote"] == "relay" || values["remote"] == "prflx")) {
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
  for (const auto& [key, value] : Read().fields) {
    if (FieldAllowed(key, value, false)) {
      d.Set(key, value);
    }
  }
  std::string result = "DIAG " + Json(d);
  return result.size() <= kMaxWire ? result : std::string();
}
bool Import(std::string_view line) {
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
  for (const auto& [key, value] : Read().fields) {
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
  for (auto [key, value] : *d) {
    if (value.is_string() && FieldAllowed(key, value.GetString(), true)) {
      s.view.fields["peer_" + key] = value.GetString();
    }
  }
  return true;
}
void ReceivedFrame(int w, int h) {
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
  AddSample(s, {.at = {}, .paint = 1});
}
void EncodedFrame(size_t bytes, int w, int h) {
  auto& s = Get();
  base::AutoLock lock(s.lock);
  if (s.view.ended) {
    return;
  }
  if (!bytes || bytes > kMaxArchive || w <= 0 || h <= 0 || w > 32768 ||
      h > 32768) {
    return;
  }
  s.view.fields["width"] = base::NumberToString(w);
  s.view.fields["height"] = base::NumberToString(h);
  AddSample(s, {.at = {}, .encode = 1, .bytes = bytes});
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
        name != "session.json" && name != "events.jsonl" && name != "LICENSE" &&
        name != "THIRD_PARTY_NOTICES.txt" &&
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
