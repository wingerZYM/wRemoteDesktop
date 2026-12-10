#include "remote_desktop/app/support/support.h"

#include <algorithm>
#include <chrono>

#include "base/strings/string_number_conversions.h"
#include "base/strings/stringprintf.h"
#include "build/build_config.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/support/notices.h"

namespace remote_desktop::support {
using l10n::Id;
using l10n::Tr;
std::string PageTitle(Page page) {
  return Tr(page == Page::kAbout        ? Id::kAboutApp
            : page == Page::kLicenses   ? Id::kOpenSource
            : page == Page::kConnection ? Id::kConnectionInfo
                                        : Id::kExportDiagnostics);
}
std::string AboutVersion() {
  return "v" WRD_DISPLAY_VERSION;
}
std::string AboutPlatform() {
#if BUILDFLAG(IS_WIN)
  const char* platform = "Windows";
#elif BUILDFLAG(IS_MAC)
  const char* platform = "macOS";
#else
  const char* platform = "Linux";
#endif
#if defined(ARCH_CPU_ARM64)
  const char* arch = "arm64";
#else
  const char* arch = "x64";
#endif
  return std::string(
             Tr(diagnostics::Read().host ? Id::kAboutHost : Id::kAboutViewer)) +
         " · " + platform + " " + arch;
}
std::string ConnectionText(const diagnostics::Snapshot& snapshot) {
  auto get = [&](const std::string& name) {
    auto it = snapshot.fields.find(name);
    return it == snapshot.fields.end() ? std::string(Tr(Id::kNotReported))
                                       : it->second;
  };
  auto number = [&](const std::string& name, const char* unit) {
    auto it = snapshot.fields.find(name);
    return it == snapshot.fields.end() ? std::string("—") : it->second + unit;
  };
  std::string text;
  auto row = [&](Id key, const std::string& value) {
    text += std::string(Tr(key)) + ":  " + value + "\n";
  };
  row(Id::kSessionState, !snapshot.has_session ? Tr(Id::kNotConnected)
                         : snapshot.ended      ? Tr(Id::kLastSession)
                                               : Tr(Id::kCurrentSession));
  if (!snapshot.has_session) {
    return text + "\n" + Tr(Id::kConnectForDetails);
  }
  std::string event = get("state");
  for (auto [code, label] :
       {std::pair{"STARTING", Id::kSupportStarting},
        {"READY", Id::kSupportReady},
        {"REQUESTING", Id::kContactingPeer},
        {"CONNECTING", Id::kContactingPeer},
        {"CONSENT_REQUIRED", Id::kSupportAwaitingConsent},
        {"CONSENT_ACCEPTED", Id::kConsentAccepted},
        {"CONNECTED", Id::kSupportConnected},
        {"FIRST_FRAME", Id::kSupportVideoReady},
        {"DISCONNECTED", Id::kDisconnected},
        {"LOCAL_DISCONNECT", Id::kDisconnected},
        {"CANCELED", Id::kCanceled},
        {"PROCESS_EXIT", Id::kSessionEnded},
        {"PROCESS_ERROR", Id::kSupportProcessError},
        {"UNREACHABLE", Id::kUnreachable},
        {"CONFIG_ERROR", Id::kMissingConfig},
        {"CERT_INVALID", Id::kInvalidCert},
        {"PIN_MISMATCH", Id::kPinMismatch},
        {"ADMISSION_DENIED", Id::kHostAdmissionDenied},
        {"CAPACITY_FULL", Id::kSignalingFull},
        {"RATE_LIMIT", Id::kRateLimited},
        {"HOST_ERROR", Id::kGetNewCode},
        {"CONSENT_DECLINED",
         snapshot.host ? Id::kDeclined : Id::kRemoteDeclined},
        {"CONSENT_TIMEOUT", Id::kTimedOut}}) {
    if (event == code) {
      event = std::string(Tr(label)) + " (" + code + ")";
      break;
    }
  }
  row(Id::kSessionEvent, event);
  const auto instant =
      base::Time::FromMillisecondsSinceUnixEpoch(snapshot.captured_ms);
  base::Time::Exploded utc;
  instant.UTCExplode(&utc);
  row(Id::kSnapshotTime,
      base::StringPrintf("%04d-%02d-%02d %02d:%02d:%02d UTC", utc.year,
                         utc.month, utc.day_of_month, utc.hour, utc.minute,
                         utc.second));
  row(Id::kConnectionRoute, get("route") == "relay"    ? Tr(Id::kRelayed)
                            : get("route") == "direct" ? Tr(Id::kDirect)
                                                       : Tr(Id::kNotReported));
  row(Id::kLocalTransport, get("transport"));
  row(snapshot.host ? Id::kRoundTripPeer : Id::kRoundTrip,
      number(snapshot.host ? "peer_rtt_ms" : "rtt_ms", " ms"));
  row(snapshot.host ? Id::kVideoSendRate : Id::kVideoReceiveRate,
      number("video_bps", " bit/s"));
  text += "\n";
  row(Id::kVideoResolution, get("width") + " × " + get("height"));
  if (snapshot.host) {
    row(Id::kEncodeFps, number("encode_fps", " fps"));
  } else {
    row(Id::kReceiveFps, number("receive_fps", " fps"));
    row(Id::kPaintFps, number("paint_fps", " fps"));
  }
  auto codec = [&](const std::string& prefix) {
    auto backend = get(prefix + "backend");
    bool hardware = backend == "hardware" || backend == "D3D11" ||
                    backend == "VA-API" || backend == "VideoToolbox-hardware";
    bool software = backend == "software" || backend == "libaom" ||
                    backend == "OpenH264" || backend == "dav1d" ||
                    backend == "MediaFoundation-software" ||
                    backend == "VideoToolbox-software";
    if (hardware || software) {
      backend =
          std::string(Tr(hardware ? Id::kHardwareCodec : Id::kSoftwareCodec)) +
          " · " + backend;
    }
    return get(prefix + "codec") + " / " + backend;
  };
  row(Id::kPeerReportAge, number("peer_age_ms", " ms"));
  row(snapshot.host ? Id::kLocalEncoder : Id::kPeerEncoder,
      codec(snapshot.host ? "encoder_" : "peer_encoder_"));
  row(snapshot.host ? Id::kPeerDecoder : Id::kLocalDecoder,
      codec(snapshot.host ? "peer_decoder_" : "decoder_"));
  row(snapshot.host ? Id::kPeerRenderer : Id::kLocalRenderer,
      get(snapshot.host ? "peer_renderer" : "renderer"));
  for (auto prefix :
       {"encoder_", "decoder_", "peer_encoder_", "peer_decoder_"}) {
    auto it = snapshot.fields.find(std::string(prefix) + "fallback");
    if (it != snapshot.fields.end()) {
      row(Id::kHardwareFallback, std::string(prefix) + it->second);
    }
  }
  row(Id::kCaptureTime, number("capture_ms", " ms"));
  row(Id::kEncodeTime, number("encode_ms", " ms"));
  text += "\n" + std::string(Tr(Id::kStatsExplanation));
  return text;
}
ConnectionView::ConnectionView() = default;
ConnectionView::~ConnectionView() = default;
ConnectionView::ConnectionView(const ConnectionView&) = default;
ConnectionView& ConnectionView::operator=(const ConnectionView&) = default;
ConnectionView::ConnectionView(ConnectionView&&) noexcept = default;
ConnectionView& ConnectionView::operator=(ConnectionView&&) noexcept = default;
ConnectionView PresentConnection(const diagnostics::Snapshot& s) {
  ConnectionView v;
  auto get = [&](const std::string& key) {
    auto it = s.fields.find(key);
    return it == s.fields.end() ? std::string() : it->second;
  };
  auto number = [&](const std::string& key, const char* unit) {
    auto value = get(key);
    return value.empty() ? std::string("—") : value + unit;
  };
  auto fact = [](Id label, std::string value, std::string detail = {}) {
    return ConnectionFact{Tr(label), std::move(value), std::move(detail)};
  };
  auto codec = [&](Id label, const std::string& prefix, bool peer) {
    auto format = get(prefix + "codec"), backend = get(prefix + "backend");
    bool hardware = backend == "hardware" || backend == "D3D11" ||
                    backend == "VA-API" || backend == "VideoToolbox-hardware";
    bool software = backend == "software" || backend == "libaom" ||
                    backend == "OpenH264" || backend == "dav1d" ||
                    backend == "MediaFoundation-software" ||
                    backend == "VideoToolbox-software";
    std::string value = format.empty() ? "—" : format;
    if (hardware || software) {
      value += " · " + std::string(Tr(hardware ? Id::kHardwareCodec
                                               : Id::kSoftwareCodec));
    }
    std::string detail = peer ? Tr(Id::kPeerReported) : "";
    if (!backend.empty()) {
      if (!detail.empty()) {
        detail += " · ";
      }
      detail += backend;
    }
    return fact(label, value, detail);
  };
  v.state = Tr(!s.has_session ? Id::kNotConnected
               : s.ended      ? Id::kSessionEnded
               : get("state") == "FIRST_FRAME" || get("state") == "CONNECTED"
                   ? Id::kSupportConnected
                   : Id::kSupportStarting);
  if (s.has_session && !s.ended && get("state") != "FIRST_FRAME" &&
      get("state") != "CONNECTED") {
    for (auto [event, id] : {std::pair{"UNREACHABLE", Id::kUnreachable},
                             {"READY", Id::kSupportReady},
                             {"REQUESTING", Id::kContactingPeer},
                             {"CONSENT_REQUIRED", Id::kSupportAwaitingConsent},
                             {"CONSENT_ACCEPTED", Id::kConsentAccepted},
                             {"CONSENT_DECLINED", Id::kRemoteDeclined},
                             {"CONSENT_TIMEOUT", Id::kTimedOut}}) {
      if (get("state") == event) {
        v.state = Tr(id);
      }
    }
  }
  v.note = Tr(!s.has_session ? Id::kConnectForDetails
              : s.ended      ? Id::kSessionEndedNote
                             : Id::kSessionLiveNote);
  if (s.has_session) {
    int64_t seconds =
        std::max<int64_t>(0, (s.captured_ms - s.started_ms) / 1000);
    v.duration = std::string(Tr(Id::kDuration)) + " " +
                 base::StringPrintf("%02lld:%02lld",
                                    static_cast<long long>(seconds / 60),
                                    static_cast<long long>(seconds % 60));
  }
  std::string rate = "—";
  double bits;
  if (base::StringToDouble(get("video_bps"), &bits)) {
    rate = base::StringPrintf("%.1f %s", bits / (bits >= 1e6 ? 1e6 : 1e3),
                              bits >= 1e6 ? "Mbps" : "Kbps");
  }
  auto transport = get("transport");
  if (transport == "tls") {
    transport = "TLS";
  } else if (transport == "tcp") {
    transport = "TCP";
  } else if (transport == "udp") {
    transport = "UDP";
  }
  v.network = {
      fact(Id::kConnectionRoute, get("route") == "relay"    ? Tr(Id::kRelayed)
                                 : get("route") == "direct" ? Tr(Id::kDirect)
                                                            : "—"),
      fact(Id::kTransportShort, transport.empty() ? "—" : transport),
      fact(Id::kRoundTripShort,
           number(s.host ? "peer_rtt_ms" : "rtt_ms", " ms")),
      fact(Id::kVideoRateShort, rate)};
  auto width = get("width"), height = get("height");
  v.video = {
      fact(Id::kVideoResolution,
           width.empty() || height.empty() ? "—" : width + " × " + height),
      fact(s.host ? Id::kEncodeFps : Id::kFpsPair,
           s.host ? number("encode_fps", " fps")
                  : number("receive_fps", "") + " / " +
                        number("paint_fps", "") + " fps"),
      codec(s.host ? Id::kEncoderShort : Id::kPeerEncoderShort,
            s.host ? "encoder_" : "peer_encoder_", !s.host),
      codec(s.host ? Id::kPeerDecoderShort : Id::kDecoderShort,
            s.host ? "peer_decoder_" : "decoder_", s.host),
      fact(s.host ? Id::kPeerRendererShort : Id::kRendererShort,
           get(s.host ? "peer_renderer" : "renderer").empty()
               ? "—"
               : get(s.host ? "peer_renderer" : "renderer"),
           s.host ? Tr(Id::kPeerReported) : "")};
  return v;
}
std::string LicenseHeading(int selected) {
  return selected == 0
             ? "BSD 3-Clause License"
             : Tr(selected == 1 ? Id::kThirdPartyLicense : Id::kRustLicense);
}
std::string NoticeText(int selected) {
  return Notice(selected == 2 ? 3 : selected);
}
diagnostics::Bundle LicenseBundle() {
  diagnostics::Bundle bundle;
  bundle.files["LICENSE"] = Notice(0);
  bundle.files["THIRD_PARTY_NOTICES.txt"] = Notice(1);
  bundle.files["RUST_LIBRARY_NOTICES.html"] = Notice(2);
  return bundle;
}
const char* ProjectUrl() {
  return "https://github.com/wingerZYM/wRemoteDesktop";
}
const char* HelpUrl() {
  return l10n::EffectiveLanguage() == l10n::Language::kChinese
             ? "https://github.com/wingerZYM/wRemoteDesktop/blob/master/"
               "README_CN.md"
             : "https://github.com/wingerZYM/wRemoteDesktop#readme";
}
const char* FeedbackUrl() {
  return "https://github.com/wingerZYM/wRemoteDesktop/issues";
}
const char* ReleasesUrl() {
  return "https://github.com/wingerZYM/wRemoteDesktop/releases";
}
ExportJob::ExportJob(diagnostics::Bundle bundle, base::FilePath destination)
    : result_(std::async(
          std::launch::async,
          [bundle = std::move(bundle), destination = std::move(destination)] {
            return diagnostics::SaveZip(bundle, destination);
          })) {}
ExportJob::~ExportJob() = default;
bool ExportJob::ready() const {
  return result_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}
bool ExportJob::result() {
  return result_.get();
}
}  // namespace remote_desktop::support
