#include "remote_desktop/shared/diagnostics.h"

#include <algorithm>
#include <cstdio>

#include "base/at_exit.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/time/time_override.h"
#include "remote_desktop/shared/adaptive_video.h"
#include "remote_desktop/shared/video_feedback.h"
#include "remote_desktop/shared/video_measurements.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/zlib/google/zip.h"

namespace ds = remote_desktop::diagnostics;
TEST(DiagnosticsTest, RouteSwitchRequiresFreshReceptionAndDistinctPaint) {
  base::AtExitManager exit;
  static base::TimeTicks now;
  // Initialize Windows' clock source before installing the overrides.
  // Its lazy first use can otherwise replace the mocked ticks function.
  now = base::TimeTicks::Now();
  base::subtle::ScopedTimeClockOverrides clock(
      [] { return base::Time::UnixEpoch() + (now - base::TimeTicks()); },
      [] { return now; }, nullptr);
  ds::Begin(false);
  auto select = [](bool relay) {
    ds::Observe(relay ? "ICE_SELECTED local=relay remote=host transport=tcp"
                      : "ICE_SELECTED local=host remote=host transport=udp");
  };
  auto rates = [](bool receive, bool paint) {
    const auto snapshot = ds::Read();
    EXPECT_EQ(snapshot.fields.at("receive_fps") != "0", receive);
    EXPECT_EQ(snapshot.fields.at("paint_fps") != "0", paint);
  };
  select(false);
  ds::ReceivedFrame(800, 600);
  ds::PaintedFrame("Cairo", 1);
  now += base::Seconds(1);
  rates(true, true);
  uint64_t serial = 1;
  for (bool relay : {true, false}) {
    select(relay);
    ds::PaintedFrame("Cairo", serial);
    rates(false, false);
    ds::ReceivedFrame(800, 600);
    rates(true, false);
    ds::PaintedFrame("Cairo", ++serial);
    rates(true, true);
    for (int i = 0; i < 6; ++i) {
      now += base::Seconds(1);
      ds::ReceivedFrame(800, 600);
      ds::PaintedFrame("Cairo", ++serial);
      rates(true, true);
    }
  }
  now += base::Seconds(5) + base::Milliseconds(1);
  rates(false, false);
  ds::End(true);
}

TEST(DiagnosticsTest, ThreeSelectionsBetweenSamplesKeepTheirOwnGeneration) {
  base::AtExitManager exit;
  ds::Begin(false);
  ds::Observe("ICE_SELECTED local=relay remote=relay transport=tcp");
  const auto first = ds::Read();
  ASSERT_TRUE(first.fields.contains("ice_generation"));
  EXPECT_EQ(first.fields.at("ice_generation"), "1");
  ds::Observe("ICE_SELECTED local=relay remote=host transport=tcp");
  const auto middle = ds::Read();
  EXPECT_EQ(middle.fields.at("ice_generation"), "2");
  EXPECT_EQ(middle.fields.at("route"), "relay");
  EXPECT_EQ(middle.fields.at("ice_local"), "relay");
  EXPECT_EQ(middle.fields.at("ice_remote"), "host");
  ds::Observe("ICE_SELECTED local=host remote=host transport=udp");
  const auto last = ds::Read();
  // The middle pair may be shorter than the duplicate-event suppression
  // window. Keep every selection in the bounded local event history.
  EXPECT_EQ(std::ranges::count(last.events, "ICE_SELECTED", &ds::Event::name),
            3);
  EXPECT_EQ(last.fields.at("ice_generation"), "3");
  EXPECT_EQ(last.fields.at("route"), "direct");
  ds::End(true);
}

TEST(DiagnosticsTest, ResolvePeerReflexiveWithoutInventingASwitch) {
  base::AtExitManager exit;
  ds::Begin(false);
  ds::Observe("ICE_SELECTED local=host remote=prflx transport=udp");
  ds::ReceivedFrame(800, 600);
  ds::PaintedFrame("Cairo", 1);
  EXPECT_EQ(ds::Read().fields.at("route"), "direct");
  ds::Observe("ICE_RESOLVED generation=1 remote=relay");
  const auto corrected = ds::Read();
  ASSERT_TRUE(corrected.fields.contains("ice_resolved_remote"));
  EXPECT_EQ(
      std::ranges::count(corrected.events, "ICE_SELECTED", &ds::Event::name),
      1);
  EXPECT_EQ(
      std::ranges::count(corrected.events, "ICE_RESOLVED", &ds::Event::name),
      1);
  EXPECT_EQ(ds::PeerSnapshot().find("ice_"), std::string::npos);
  EXPECT_EQ(corrected.fields.at("ice_resolved_remote"), "relay");
  EXPECT_EQ(corrected.fields.at("ice_remote"), "prflx");
  EXPECT_EQ(corrected.fields.at("ice_generation"), "1");
  EXPECT_EQ(corrected.fields.at("route"), "relay");
  EXPECT_EQ(corrected.fields.at("transport"), "udp");
  EXPECT_NE(corrected.fields.at("paint_fps"), "0");
  ds::Observe("ICE_SELECTED local=host remote=prflx transport=udp");
  ds::Observe("ICE_RESOLVED generation=1 remote=relay");
  ds::Observe("ICE_RESOLVED generation=2 remote=private");
  const auto next = ds::Read();
  EXPECT_FALSE(next.fields.contains("ice_resolved_remote"));
  EXPECT_EQ(next.fields.at("route"), "direct");
  EXPECT_EQ(next.fields.at("paint_fps"), "0");
  ds::Observe("ICE_RESOLVED generation=2 remote=host");
  ds::Observe("ICE_RESOLVED generation=2 remote=relay");
  EXPECT_EQ(ds::Read().fields.at("ice_resolved_remote"), "host");
  EXPECT_EQ(ds::Read().fields.at("route"), "direct");
  ds::End(true);
}

TEST(DiagnosticsTest, RedactionAndExport) {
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
  EXPECT_EQ(first.fields.at("route"), "relay");
  EXPECT_EQ(first.fields.at("transport"), "tls");
  EXPECT_EQ(first.fields.at("decoder_backend"), "VA-API");
  EXPECT_TRUE(!first.fields.contains("video_bps"));
  EXPECT_TRUE(!ds::ImportPeer("invalid"));
  EXPECT_TRUE(!ds::ImportPeer("{\"schema\":2}"));
  EXPECT_TRUE(!ds::ImportPeer(std::string(2049, 'x')));
  EXPECT_TRUE(ds::ImportPeer(
      R"({"schema":1,"encoder_codec":"AV1","encoder_backend":"libaom","route":"direct","ice_remote":"relay","ice_generation":"12","state":"CONNECTED","code":"secret","width":"99999999999","video_bps":"nan","peer_renderer":"Metal"})"));
  auto peer = ds::Read();
  EXPECT_EQ(peer.fields.at("peer_encoder_backend"), "libaom");
  EXPECT_TRUE(!peer.fields.contains("peer_state"));
  EXPECT_FALSE(peer.fields.contains("peer_ice_generation"));
  EXPECT_FALSE(peer.fields.contains("peer_ice_remote"));
  EXPECT_TRUE(!peer.fields.contains("peer_route"));
  EXPECT_TRUE(!peer.fields.contains("peer_width"));
  EXPECT_TRUE(!peer.fields.contains("peer_video_bps"));
  EXPECT_TRUE(!peer.fields.contains("peer_peer_renderer"));
  ds::ReceivedFrame(1920, 1080);
  ds::PaintedFrame("D3D11", 1);
  EXPECT_EQ(ds::Read().fields.at("renderer"), "D3D11");
  ds::PaintedFrame("OpenGL", 1);
  auto painted = ds::Read();
  EXPECT_TRUE(!painted.fields.contains("video_bps"));
  ds::VideoTiming(4096, 42, 3, 5);
  ds::Observe("VIDEO_DECODER_FALLBACK codec=H264 reason=decode");
  ds::Observe("VIDEO_DECODER codec=H264 backend=MediaFoundation-software");
  ds::End(true);
  auto frozen = ds::Read();
  EXPECT_TRUE(frozen.ended);
  EXPECT_EQ(frozen.fields.at("decoder_fallback"), "decode");
  EXPECT_TRUE(frozen.fields.contains("video_bps"));
  ds::Observe("CONNECTED");
  ds::ReceivedFrame(1, 1);
  ds::PaintedFrame("Cairo", 2);
  ds::VideoTiming(100, 1, 1, 1);
  EXPECT_TRUE(!ds::Import("DIAG {\"schema\":1,\"renderer\":\"GDI\"}"));
  EXPECT_TRUE(!ds::ImportPeer("{\"schema\":1,\"renderer\":\"GDI\"}"));
  EXPECT_TRUE(ds::Read().fields == frozen.fields);
  auto bundle = ds::MakeBundle(frozen, true, true);
  auto preview = bundle.Preview();
  for (auto secret :
       {"123456789012", "secret", "private", "192.0.2.1", "adapter"}) {
    EXPECT_EQ(preview.find(secret), std::string::npos);
  }
  auto minimal = ds::MakeBundle(frozen, false, false);
  EXPECT_EQ(minimal.files.size(), 2u);
  // Even a forged in-process snapshot cannot bypass export's allowlist.
  frozen.fields["path"] = "/home/private";
  frozen.fields["ice_remote"] = "private";
  frozen.fields["ice_resolved_remote"] = "private";
  frozen.fields["ice_generation"] = "private";
  frozen.fields["decoder_backend"] = "private";
  frozen.events.push_back({frozen.captured_ms, "private"});
  EXPECT_EQ(ds::MakeBundle(frozen, true, true).Preview().find("private"),
            std::string::npos);
  base::ScopedTempDir directory;
  EXPECT_TRUE(directory.CreateUniqueTempDir());
  auto zip = directory.GetPath().AppendASCII("test.zip");
  EXPECT_TRUE(ds::SaveZip(bundle, zip));
  auto extracted = directory.GetPath().AppendASCII("extract");
  EXPECT_TRUE(zip::Unzip(zip, extracted));
  for (const auto& [name, content] : bundle.files) {
    std::string actual;
    EXPECT_TRUE(base::ReadFileToString(extracted.AppendASCII(name), &actual));
    EXPECT_EQ(actual, content);
  }
  std::string original;
  EXPECT_TRUE(base::ReadFileToString(zip, &original));
  bundle.files["../escape"] = "invalid";
  EXPECT_TRUE(!ds::SaveZip(bundle, zip));
  std::string after;
  EXPECT_TRUE(base::ReadFileToString(zip, &after));
  EXPECT_EQ(after, original);
  ds::Begin(true);
  EXPECT_TRUE(ds::Read().fields.size() == 1);
  EXPECT_TRUE(!ds::Read().ended);
  ds::EncodedFrame(1200, 640, 480);
  ds::VideoViewportSample(4096, 2160, 1920, 1080, 4.5);
  ds::WebrtcVideoRate(6200000, 6000000);
  ds::VideoToolboxRate(6000000);
  auto wire = ds::WireSnapshot();
  EXPECT_LE(wire.size(), 3072u);
  ds::Begin(true);
  EXPECT_TRUE(ds::Import(wire));
  EXPECT_EQ(ds::Read().fields.at("width"), "640");
  EXPECT_EQ(ds::Read().fields.at("desktop_w"), "4096");
  EXPECT_EQ(ds::Read().fields.at("viewer_h"), "1080");
  EXPECT_EQ(ds::Read().fields.at("scale_ms"), "4.5");
  EXPECT_EQ(ds::Read().fields.at("requested_video_bps"), "6200000");
  EXPECT_EQ(ds::Read().fields.at("vt_average_bps"), "6000000");
  EXPECT_EQ(ds::Read().fields.at("state"), "STARTING");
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
  EXPECT_EQ(reading.encoded.keys, 1u);
  EXPECT_EQ(reading.encoded.bytes, 1024u);
  reading.time_ms = 2000;
  reading.streams["private-192.0.2.1"] = {};
  reading.rtt_ms = 0;
  reading.route = 1;
  remote_desktop::video_input_frames = 14;
  remote_desktop::video_motion_frames = 7;
  remote_desktop::extrapolated_frames = 23;
  remote_desktop::allow_h264_refinement = true;
  remote_desktop::h264_budget_skipped = 1;
  remote_desktop::h264_budget_limited = 2;
  remote_desktop::h264_recheck_requested = 1;
  remote_desktop::h264_recheck_polled = 1;
  remote_desktop::h264_recheck_allowed = 1;
  remote_desktop::h264_refine_skipped = 1;
  remote_desktop::h264_refine_sent = 1;
  remote_desktop::h264_refine_bytes = 131313;
  ds::Adaptation("stable", "on", 2, 8000000, 4300000, 5500000, 5500000, true,
                 10, 1, 0, false, true, 2);
  auto& measurements = remote_desktop::VideoMeasurements::Get();
  measurements.Select(1);
  measurements.Decode(2, true, true, true);
  measurements.Decode(1, false, true, false);
  measurements.Present(3500, 1);
  auto measured = measurements.Select(1);
  EXPECT_EQ(measured.submitted, 1u);
  EXPECT_EQ(measured.errors, 0u);
  EXPECT_EQ(measured.silent, 1u);
  EXPECT_EQ(measured.paint_us, 3500u);
  EXPECT_EQ(measurements.Select(2).submitted, 0u);
  EXPECT_EQ(measurements.Select(2).paints, 0u);
  auto feedback = remote_desktop::VideoFeedback::Parse(
      "1,3,7,1000,1,0,30,28,14,13,44000,3500,0,1,0,0,1");
  EXPECT_TRUE(feedback);
  ds::DeviceFeedback(*feedback, {}, "decode",
                     {true, true, 30, 2500, 2000, 5000});
  const auto start = base::TimeTicks() + base::Seconds(10);
  ds::SourceCapture(10800, false);
  ds::SourceCapture(10900, true);
  ds::SourceCapture(10950, false);
  ds::SourceCapture(11200, false);
  ds::SourceCapture(11450, false);
  ds::H264StopInput(11000, 11500);
  // Later source changes cannot retime an already consumed request.
  ds::SourceCapture(11550, true);
  remote_desktop::VideoInterval interval{1000, 1024, 1, 1, 1000, 24, 1, 0};
  interval.timing = remote_desktop::PacketSendTiming{8, 140000};
  remote_desktop::H264Observation::Sample shadow;
  shadow.progress = {69321, 9152, 4519, 125};
  shadow.estimate = {69321, 67151, true, 67048, 46};
  auto record = ds::RecordVideoInterval(reading, interval, start, shadow);
  EXPECT_NE(record.find(R"("h264_input_queue_bytes":"4519")"),
            std::string::npos);
  EXPECT_NE(record.find(R"("h264_qp46_bytes":"67151")"), std::string::npos);
  EXPECT_NE(record.find(R"("h264_first_delta_bytes":"67048")"),
            std::string::npos);
  EXPECT_NE(record.find("\"rtp_packets_sent\":\"8\""), std::string::npos);
  EXPECT_NE(record.find("\"rtp_send_delay_us\":\"140000\""), std::string::npos);
  EXPECT_NE(record.find("\"h264_stop_arm_ms\":\"1000\""), std::string::npos);
  EXPECT_NE(record.find("\"h264_stop_input_ms\":\"1500\""), std::string::npos);
  EXPECT_NE(record.find("\"source_previous_ms\":\"800\""), std::string::npos);
  EXPECT_NE(record.find("\"source_changed_ms\":\"900\""), std::string::npos);
  EXPECT_NE(record.find("\"source_quiet_ms\":\"950\""), std::string::npos);
  EXPECT_TRUE(record.starts_with("VIDEO_SAMPLE "));
  EXPECT_NE(record.find("decode_input"), std::string::npos);
  EXPECT_NE(record.find("device_reason"), std::string::npos);
  EXPECT_LE(record.size(), 3072u);
  EXPECT_EQ(record.find("private"), std::string::npos);
  EXPECT_EQ(record.find("192.0.2.1"), std::string::npos);
  const auto fields = ds::Read().fields;
  EXPECT_EQ(fields.at("device_reason"), "decode");
  EXPECT_EQ(fields.at("decode_input"), "28");
  EXPECT_EQ(fields.at("host_encode_us"), "5000");
  EXPECT_EQ(fields.at("adapt_reason"), "stable");
  EXPECT_EQ(fields.at("encoder_moving"), "0");
  EXPECT_EQ(fields.at("encoder_inputs"), "14");
  EXPECT_EQ(fields.at("encoder_changes"), "7");
  EXPECT_EQ(fields.at("extrapolated_frames"), "23");
  EXPECT_EQ(fields.at("h264_refine_allowed"), "1");
  EXPECT_EQ(fields.at("h264_refine_skipped"), "1");
  EXPECT_EQ(fields.at("h264_refine_sent"), "1");
  EXPECT_EQ(fields.at("h264_refine_bytes"), "131313");
  EXPECT_EQ(fields.at("h264_budget_skipped"), "1");
  EXPECT_EQ(fields.at("h264_budget_limited"), "2");
  EXPECT_EQ(fields.at("h264_recheck_requested"), "1");
  EXPECT_EQ(fields.at("h264_recheck_polled"), "1");
  EXPECT_EQ(fields.at("h264_recheck_allowed"), "1");
  EXPECT_EQ(fields.at("h264_refine_rejected"), "0");
  EXPECT_EQ(fields.at("capture_moving"), "1");
  EXPECT_EQ(fields.at("moving"), "1");
  EXPECT_EQ(fields.at("adaptive_mode"), "on");
  EXPECT_EQ(fields.at("initial_bps"), "4300000");
  EXPECT_EQ(fields.at("hard_bps"), "8000000");
  EXPECT_EQ(fields.at("limit_ok"), "1");
  EXPECT_EQ(fields.at("sender_count"), "2");
  EXPECT_EQ(fields.at("sender_failures"), "1");
  EXPECT_EQ(fields.at("pair_rtt_ms"), "0");
  EXPECT_TRUE(!fields.contains("available_bps"));
  EXPECT_EQ(fields.at("encoder_path"), "vea");
  EXPECT_EQ(fields.at("encoder_request_bps"), "4800000");
  EXPECT_EQ(fields.at("retry_bytes"), "24");
  auto peer_report = ds::PeerSnapshot();
  EXPECT_EQ(peer_report.find("rtp_packets_sent"), std::string::npos);
  EXPECT_EQ(peer_report.find("rtp_send_delay_us"), std::string::npos);
  for (auto key : {"sender_count",
                   "limit_bps",
                   "encoder_request_bps",
                   "encoder_path",
                   "pair_rtt_ms",
                   "retry_bytes",
                   "adapt_reason",
                   "hard_bps",
                   "initial_bps",
                   "h264_input_queue_bytes",
                   "h264_history_used",
                   "h264_qp46_bytes",
                   "h264_progress_candidate",
                   "h264_first_delta_bytes",
                   "h264_first_delta_qp",
                   "h264_progress_age_ms",
                   "adaptive_mode",
                   "device_reason",
                   "decode_input",
                   "visible",
                   "host_encode_us",
                   "encoder_inputs",
                   "encoder_changes",
                   "extrapolated_frames",
                   "h264_refine_sent",
                   "h264_budget_skipped",
                   "h264_recheck_requested",
                   "h264_recheck_polled",
                   "h264_recheck_allowed",
                   "h264_budget_limited",
                   "h264_stop_arm_ms",
                   "h264_stop_input_ms",
                   "source_previous_ms",
                   "source_changed_ms",
                   "source_quiet_ms"}) {
    EXPECT_EQ(peer_report.find(key), std::string::npos);
  }
  auto before_fallback = ds::WireSnapshot();
  auto next_sample = [&] {
    return ds::RecordVideoInterval(reading, std::nullopt, start);
  };
  EXPECT_EQ(next_sample().find("h264_stop_"), std::string::npos);
  EXPECT_TRUE(!ds::Read().fields.contains("rtp_packets_sent"));
  EXPECT_TRUE(!ds::Read().fields.contains("h264_qp46_bytes"));
  EXPECT_TRUE(!ds::Read().fields.contains("h264_input_queue_bytes"));
  EXPECT_TRUE(!ds::Read().fields.contains("rtp_send_delay_us"));
  ds::H264StopInput(11990, 12001);
  EXPECT_EQ(next_sample().find("h264_stop_"), std::string::npos);
  reading.time_ms = 3000;
  EXPECT_NE(next_sample().find("h264_stop_input_ms"), std::string::npos);
  ds::H264StopInput(9999, 10000);
  EXPECT_EQ(next_sample().find("h264_stop_"), std::string::npos);
  auto source = [&] {
    ds::ResetSourceTiming();
    ds::SourceCapture(12300, true);
    ds::SourceCapture(12400, true);
    ds::SourceCapture(12430, false);
  };
  auto has_source = [&](int64_t arm, int64_t input) {
    ds::H264StopInput(arm, input);
    auto line = next_sample();
    EXPECT_NE(line.find("h264_stop_input_ms"), std::string::npos);
    return line.find("source_changed_ms") != std::string::npos;
  };
  source();
  EXPECT_TRUE(has_source(12430, 12680));
  EXPECT_EQ(next_sample().find("source_quiet_ms"), std::string::npos);
  EXPECT_TRUE(!has_source(12429, 12460));  // Quiet capture after request.
  EXPECT_TRUE(!has_source(12430, 12681));  // No recent capture.
  ds::SourceCapture(12681, false);         // Gap inside a quiet tail.
  EXPECT_TRUE(!has_source(12682, 12690));
  source();
  ds::SourceCapture(12450, true);  // Another source update.
  EXPECT_TRUE(!has_source(12440, 12480));
  ds::SourceCapture(12460, false);
  EXPECT_TRUE(has_source(12461, 12480));
  ds::SourceCapture(12459, false);  // Clock regressed.
  EXPECT_TRUE(!has_source(12461, 12480));
  source();
  ds::ResetSourceTiming();
  ds::SourceCapture(12450, false);
  EXPECT_TRUE(!has_source(12460, 12480));
  source();
  reading.streams["second"] = {};
  EXPECT_TRUE(!has_source(12460, 12480));
  reading.streams.erase("second");
  ds::H264StopInput(12000, 13000);
  ds::ClearFeedback();
  ds::ClearAdaptation();
  EXPECT_EQ(next_sample().find("h264_stop_"), std::string::npos);
  EXPECT_TRUE(!ds::Read().fields.contains("decode_input"));
  EXPECT_TRUE(!ds::Read().fields.contains("device_reason"));
  EXPECT_TRUE(!ds::Read().fields.contains("adapt_reason"));
  EXPECT_TRUE(!ds::Read().fields.contains("hard_bps"));
  EXPECT_TRUE(!ds::Read().fields.contains("initial_bps"));
  // A fixed-policy sample still includes local wrapper totals. It must
  // neither revive adaptive state nor share those totals with the peer.
  remote_desktop::video_input_frames = 21;
  remote_desktop::video_motion_frames = 11;
  remote_desktop::extrapolated_frames = 25;
  const auto fixed = next_sample();
  for (const auto* key :
       {"encoder_inputs", "encoder_changes", "extrapolated_frames"}) {
    EXPECT_NE(fixed.find(key), std::string::npos);
    EXPECT_EQ(ds::PeerSnapshot().find(key), std::string::npos);
  }
  const auto fixed_fields = ds::Read().fields;
  EXPECT_EQ(fixed_fields.at("encoder_inputs"), "21");
  EXPECT_EQ(fixed_fields.at("encoder_changes"), "11");
  EXPECT_EQ(fixed_fields.at("extrapolated_frames"), "25");
  EXPECT_TRUE(!fixed_fields.contains("adaptive_write"));
  EXPECT_TRUE(!fixed_fields.contains("proposed_bps"));
  EXPECT_TRUE(!ds::Read().fields.contains("h264_refine_allowed"));
  EXPECT_TRUE(!ds::Read().fields.contains("adaptive_mode"));
  ds::Observe("VIDEO_VEA_FALLBACK codec=H264 reason=timeout");
  EXPECT_NE(ds::ReadEncodedTotals().generation, reading.encoded.generation);
  EXPECT_TRUE(next_sample().empty());
  ds::Observe("VIDEO_LIMIT max=300000 start=0 ok=1");
  auto after_fallback = ds::WireSnapshot();
  ds::EncodedFrame(256, 1280, 720, true, true);
  const auto generation = ds::ReadEncodedTotals().generation;
  ds::EncodedFrame(128, 1920, 1080, false, false);
  EXPECT_EQ(ds::ReadEncodedTotals().generation, generation);
  EXPECT_EQ(ds::ReadEncodedTotals().bytes, 384u);
  ds::EncodedFrame(512, 1920, 1080, true, true);
  EXPECT_NE(ds::ReadEncodedTotals().generation, generation);
  EXPECT_EQ(ds::ReadEncodedTotals().bytes, 512u);

  ds::Begin(true);
  EXPECT_TRUE(ds::Import(before_fallback));
  EXPECT_TRUE(ds::Read().fields.contains("retry_bytes"));
  EXPECT_TRUE(ds::Import(after_fallback));
  auto current = ds::Read();
  EXPECT_EQ(current.fields.at("vea_fallback"), "timeout");
  EXPECT_EQ(current.fields.at("sender_count"), "0");
  EXPECT_TRUE(!current.fields.contains("encoder_request_bps"));
  EXPECT_TRUE(!current.fields.contains("encoder_path"));
  EXPECT_TRUE(!current.fields.contains("retry_bytes"));
  EXPECT_TRUE(!ds::Import("VIDEO_SAMPLE {}"));
  EXPECT_TRUE(!ds::Import("VIDEO_SAMPLE " + std::string(3073, 'x')));
  record.insert(record.size() - 1,
                R"(,"token":"private","peer_width":"5","route":"192.0.2.1")");
  EXPECT_TRUE(ds::Import(record));
  ds::End(true);
  EXPECT_TRUE(!ds::Import(record));
  auto history = ds::Read();
  EXPECT_EQ(history.video_samples.size(), 1u);
  history.video_samples.push_back({history.captured_ms, R"({"private":1})"});
  history.video_samples.push_back(
      {history.captured_ms - 900001, history.video_samples.front().json});
  const char* name = "video_samples.jsonl";
  EXPECT_TRUE(!ds::MakeBundle(history, true, false).files.contains(name));
  EXPECT_TRUE(!ds::MakeBundle(history, false, true).files.contains(name));
  auto full = ds::MakeBundle(history, true, true);
  EXPECT_EQ(full.files.at(name), history.video_samples.front().json + "\n");
  EXPECT_NE(full.files.at(name).find("primary_bytes"), std::string::npos);
  EXPECT_NE(full.files.at(name).find("h264_stop_input_ms"), std::string::npos);
  EXPECT_NE(full.files.at(name).find("rtp_packets_sent"), std::string::npos);
  EXPECT_NE(full.files.at(name).find("rtp_send_delay_us"), std::string::npos);
  EXPECT_NE(full.files.at(name).find("source_quiet_ms"), std::string::npos);
  for (auto token : {"private", "peer_width", "192.0.2.1"}) {
    EXPECT_EQ(full.Preview().find(token), std::string::npos);
  }
  EXPECT_TRUE(ds::SaveZip(full, zip));
  ds::Begin(false);
  EXPECT_TRUE(!ds::Import(record));
  EXPECT_TRUE(ds::Read().video_samples.empty());
}
