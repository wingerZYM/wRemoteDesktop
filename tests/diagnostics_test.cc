#include "remote_desktop/shared/diagnostics.h"

#include <cstdio>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "remote_desktop/shared/video_feedback.h"
#include "remote_desktop/shared/video_measurements.h"
#include "third_party/zlib/google/zip.h"

namespace ds = remote_desktop::diagnostics;
int main() {
  base::AtExitManager exit;
  ds::Begin(false);
  ds::Observe("READY 123456789012 RDS2|secret");
  ds::Observe("CHAT private message");
  ds::Observe(
      "ICE_SELECTED policy=default local=relay remote=host transport=tls "
      "candidate_protocol=udp ip=192.0.2.1");
  ds::Observe("VIDEO_DECODER codec=H264 backend=VA-API adapter=private");
  ds::Observe("FIRST_FRAME 1920x1080");
  auto first = ds::Read();
  CHECK_EQ(first.fields.at("route"), "relay");
  CHECK_EQ(first.fields.at("transport"), "tls");
  CHECK_EQ(first.fields.at("decoder_backend"), "VA-API");
  CHECK(!first.fields.contains("video_bps"));
  CHECK(!ds::ImportPeer("invalid"));
  CHECK(!ds::ImportPeer("{\"schema\":2}"));
  CHECK(!ds::ImportPeer(std::string(2049, 'x')));
  CHECK(ds::ImportPeer(
      R"({"schema":1,"encoder_codec":"AV1","encoder_backend":"libaom","route":"direct","state":"CONNECTED","code":"secret","width":"99999999999","video_bps":"nan","peer_renderer":"Metal"})"));
  auto peer = ds::Read();
  CHECK_EQ(peer.fields.at("peer_encoder_backend"), "libaom");
  CHECK(!peer.fields.contains("peer_state"));
  CHECK(!peer.fields.contains("peer_route"));
  CHECK(!peer.fields.contains("peer_width"));
  CHECK(!peer.fields.contains("peer_video_bps"));
  CHECK(!peer.fields.contains("peer_peer_renderer"));
  ds::ReceivedFrame(1920, 1080);
  ds::PaintedFrame("D3D11", 1);
  CHECK_EQ(ds::Read().fields.at("renderer"), "D3D11");
  ds::PaintedFrame("OpenGL", 1);
  auto painted = ds::Read();
  CHECK(!painted.fields.contains("video_bps"));
  ds::VideoTiming(4096, 42, 3, 5);
  ds::Observe("VIDEO_DECODER_FALLBACK codec=H264 reason=decode");
  ds::Observe("VIDEO_DECODER codec=H264 backend=MediaFoundation-software");
  ds::End(true);
  auto frozen = ds::Read();
  CHECK(frozen.ended);
  CHECK_EQ(frozen.fields.at("decoder_fallback"), "decode");
  CHECK(frozen.fields.contains("video_bps"));
  ds::Observe("CONNECTED");
  ds::ReceivedFrame(1, 1);
  ds::PaintedFrame("Cairo", 2);
  ds::VideoTiming(100, 1, 1, 1);
  CHECK(!ds::Import("DIAG {\"schema\":1,\"renderer\":\"GDI\"}"));
  CHECK(!ds::ImportPeer("{\"schema\":1,\"renderer\":\"GDI\"}"));
  CHECK(ds::Read().fields == frozen.fields);
  auto bundle = ds::MakeBundle(frozen, true, true);
  auto preview = bundle.Preview();
  for (auto secret :
       {"123456789012", "secret", "private", "192.0.2.1", "adapter"}) {
    CHECK_EQ(preview.find(secret), std::string::npos);
  }
  auto minimal = ds::MakeBundle(frozen, false, false);
  CHECK_EQ(minimal.files.size(), 2u);
  // Even a forged in-process snapshot cannot bypass export's allowlist.
  frozen.fields["path"] = "/home/private";
  frozen.fields["decoder_backend"] = "private";
  frozen.events.push_back({frozen.captured_ms, "private"});
  CHECK_EQ(ds::MakeBundle(frozen, true, true).Preview().find("private"),
           std::string::npos);
  base::ScopedTempDir directory;
  CHECK(directory.CreateUniqueTempDir());
  auto zip = directory.GetPath().AppendASCII("test.zip");
  CHECK(ds::SaveZip(bundle, zip));
  auto extracted = directory.GetPath().AppendASCII("extract");
  CHECK(zip::Unzip(zip, extracted));
  for (const auto& [name, content] : bundle.files) {
    std::string actual;
    CHECK(base::ReadFileToString(extracted.AppendASCII(name), &actual));
    CHECK_EQ(actual, content);
  }
  std::string original;
  CHECK(base::ReadFileToString(zip, &original));
  bundle.files["../escape"] = "invalid";
  CHECK(!ds::SaveZip(bundle, zip));
  std::string after;
  CHECK(base::ReadFileToString(zip, &after));
  CHECK_EQ(after, original);
  ds::Begin(true);
  CHECK(ds::Read().fields.size() == 1);
  CHECK(!ds::Read().ended);
  ds::EncodedFrame(1200, 640, 480);
  ds::VideoViewportSample(4096, 2160, 1920, 1080, 4.5);
  ds::WebrtcVideoRate(6200000, 6000000);
  ds::VideoToolboxRate(6000000);
  auto wire = ds::WireSnapshot();
  CHECK_LE(wire.size(), 3072u);
  ds::Begin(true);
  CHECK(ds::Import(wire));
  CHECK_EQ(ds::Read().fields.at("width"), "640");
  CHECK_EQ(ds::Read().fields.at("desktop_w"), "4096");
  CHECK_EQ(ds::Read().fields.at("viewer_h"), "1080");
  CHECK_EQ(ds::Read().fields.at("scale_ms"), "4.5");
  CHECK_EQ(ds::Read().fields.at("requested_video_bps"), "6200000");
  CHECK_EQ(ds::Read().fields.at("vt_average_bps"), "6000000");
  CHECK_EQ(ds::Read().fields.at("state"), "STARTING");
  ds::Begin(true);
  ds::Observe("VIDEO_LIMIT max=5500000 start=3000000 ok=1");
  ds::Observe("VIDEO_SENDER_LIMIT max=5500000 ok=0");
  ds::Observe("VIDEO_SENDER_LIMIT max=5500000 ok=1");
  ds::Observe("VIDEO_ENCODER_PATH codec=H264 path=vea");
  ds::Observe("VIDEO_ENCODER codec=H264 backend=hardware adapter=private");
  ds::WebrtcVideoRate(6000000, 5100000);
  ds::EncoderRequest(4800000);
  ds::EncodedFrame(1024, 1280, 720, true);
  remote_desktop::VideoReading reading;
  reading.encoded = ds::ReadEncodedTotals();
  CHECK_EQ(reading.encoded.keys, 1u);
  CHECK_EQ(reading.encoded.bytes, 1024u);
  reading.time_ms = 2000;
  reading.streams["private-192.0.2.1"] = {};
  reading.rtt_ms = 0;
  reading.route = 1;
  ds::Adaptation("stable", "on", 2, 8000000, 4300000, 5500000, 5500000, true,
                 10, 1, 0, false, true, 2);
  auto& measurements = remote_desktop::VideoMeasurements::Get();
  measurements.Select(1);
  measurements.Decode(2, true, true, true);
  measurements.Decode(1, false, true, false);
  measurements.Present(3500, 1);
  auto measured = measurements.Select(1);
  CHECK_EQ(measured.submitted, 1u);
  CHECK_EQ(measured.errors, 0u);
  CHECK_EQ(measured.silent, 1u);
  CHECK_EQ(measured.paint_us, 3500u);
  CHECK_EQ(measurements.Select(2).submitted, 0u);
  CHECK_EQ(measurements.Select(2).paints, 0u);
  auto feedback = remote_desktop::VideoFeedback::Parse(
      "1,3,7,1000,1,0,30,28,14,13,44000,3500,0,1,0,0,1");
  CHECK(feedback);
  ds::DeviceFeedback(*feedback, {}, "decode",
                     {true, true, 30, 2500, 2000, 5000});
  auto record = ds::RecordVideoInterval(
      reading, remote_desktop::VideoInterval{1000, 1024, 1, 1, 1000, 24, 1, 0});
  CHECK(record.starts_with("VIDEO_SAMPLE "));
  CHECK_NE(record.find("decode_input"), std::string::npos);
  CHECK_NE(record.find("device_reason"), std::string::npos);
  CHECK_LE(record.size(), 3072u);
  CHECK_EQ(record.find("private"), std::string::npos);
  CHECK_EQ(record.find("192.0.2.1"), std::string::npos);
  const auto fields = ds::Read().fields;
  CHECK_EQ(fields.at("device_reason"), "decode");
  CHECK_EQ(fields.at("decode_input"), "28");
  CHECK_EQ(fields.at("host_encode_us"), "5000");
  CHECK_EQ(fields.at("adapt_reason"), "stable");
  CHECK_EQ(fields.at("encoder_moving"), "0");
  CHECK_EQ(fields.at("capture_moving"), "1");
  CHECK_EQ(fields.at("moving"), "1");
  CHECK_EQ(fields.at("adaptive_mode"), "on");
  CHECK_EQ(fields.at("initial_bps"), "4300000");
  CHECK_EQ(fields.at("hard_bps"), "8000000");
  CHECK_EQ(fields.at("limit_ok"), "1");
  CHECK_EQ(fields.at("sender_count"), "2");
  CHECK_EQ(fields.at("sender_failures"), "1");
  CHECK_EQ(fields.at("pair_rtt_ms"), "0");
  CHECK(!fields.contains("available_bps"));
  CHECK_EQ(fields.at("encoder_path"), "vea");
  CHECK_EQ(fields.at("encoder_request_bps"), "4800000");
  CHECK_EQ(fields.at("retry_bytes"), "24");
  auto peer_report = ds::PeerSnapshot();
  for (auto key :
       {"sender_count", "limit_bps", "encoder_request_bps", "encoder_path",
        "pair_rtt_ms", "retry_bytes", "adapt_reason", "hard_bps", "initial_bps",
        "adaptive_mode", "device_reason", "decode_input", "visible",
        "host_encode_us"}) {
    CHECK_EQ(peer_report.find(key), std::string::npos);
  }
  auto before_fallback = ds::WireSnapshot();
  ds::ClearFeedback();
  ds::ClearAdaptation();
  CHECK(!ds::Read().fields.contains("decode_input"));
  CHECK(!ds::Read().fields.contains("device_reason"));
  CHECK(!ds::Read().fields.contains("adapt_reason"));
  CHECK(!ds::Read().fields.contains("hard_bps"));
  CHECK(!ds::Read().fields.contains("initial_bps"));
  CHECK(!ds::Read().fields.contains("adaptive_mode"));
  ds::Observe("VIDEO_VEA_FALLBACK codec=H264 reason=timeout");
  CHECK_NE(ds::ReadEncodedTotals().generation, reading.encoded.generation);
  CHECK(ds::RecordVideoInterval(reading, std::nullopt).empty());
  ds::Observe("VIDEO_LIMIT max=300000 start=0 ok=1");
  auto after_fallback = ds::WireSnapshot();
  ds::EncodedFrame(256, 1280, 720, true, true);
  const auto generation = ds::ReadEncodedTotals().generation;
  ds::EncodedFrame(128, 1920, 1080, false, false);
  CHECK_EQ(ds::ReadEncodedTotals().generation, generation);
  CHECK_EQ(ds::ReadEncodedTotals().bytes, 384u);
  ds::EncodedFrame(512, 1920, 1080, true, true);
  CHECK_NE(ds::ReadEncodedTotals().generation, generation);
  CHECK_EQ(ds::ReadEncodedTotals().bytes, 512u);

  ds::Begin(true);
  CHECK(ds::Import(before_fallback));
  CHECK(ds::Read().fields.contains("retry_bytes"));
  CHECK(ds::Import(after_fallback));
  auto current = ds::Read();
  CHECK_EQ(current.fields.at("vea_fallback"), "timeout");
  CHECK_EQ(current.fields.at("sender_count"), "0");
  CHECK(!current.fields.contains("encoder_request_bps"));
  CHECK(!current.fields.contains("encoder_path"));
  CHECK(!current.fields.contains("retry_bytes"));
  CHECK(!ds::Import("VIDEO_SAMPLE {}"));
  CHECK(!ds::Import("VIDEO_SAMPLE " + std::string(3073, 'x')));
  record.insert(record.size() - 1,
                R"(,"token":"private","peer_width":"5","route":"192.0.2.1")");
  CHECK(ds::Import(record));
  ds::End(true);
  CHECK(!ds::Import(record));
  auto history = ds::Read();
  CHECK_EQ(history.video_samples.size(), 1u);
  history.video_samples.push_back({history.captured_ms, R"({"private":1})"});
  history.video_samples.push_back({history.captured_ms - 900001,
                                   history.video_samples.front().json});
  const char* name = "video_samples.jsonl";
  CHECK(!ds::MakeBundle(history, true, false).files.contains(name));
  CHECK(!ds::MakeBundle(history, false, true).files.contains(name));
  auto full = ds::MakeBundle(history, true, true);
  CHECK_EQ(full.files.at(name), history.video_samples.front().json + "\n");
  CHECK_NE(full.files.at(name).find("primary_bytes"), std::string::npos);
  for (auto token : {"private", "peer_width", "192.0.2.1"})
    CHECK_EQ(full.Preview().find(token), std::string::npos);
  CHECK(ds::SaveZip(full, zip));
  ds::Begin(false);
  CHECK(!ds::Import(record));
  CHECK(ds::Read().video_samples.empty());
  puts(
      "PASS diagnostics privacy, peer schema, fallback, lifecycle, IPC and ZIP "
      "preview");
}
