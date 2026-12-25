#include <optional>
#include <string_view>

#include "base/at_exit.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/json/json_reader.h"
#include "base/strings/string_split.h"
#include "base/time/time_override.h"
#include "base/values.h"
#include "remote_desktop/shared/diagnostics.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/zlib/google/zip.h"

namespace remote_desktop::diagnostics {
namespace {

class PerformanceTest : public testing::Test {
 protected:
  static inline base::TimeTicks now;
  base::AtExitManager exit;
  std::optional<base::subtle::ScopedTimeClockOverrides> clock;

  void SetUp() override {
    // Initialize the Windows clock source before its lazy first use can
    // overwrite our tick override, even when this is the first test.
    now = base::TimeTicks::Now();
    clock.emplace(
        [] { return base::Time::UnixEpoch() + (now - base::TimeTicks()); },
        [] { return now; }, nullptr);
    Begin(false);
  }

  static void Advance(int ms) { now += base::Milliseconds(ms); }

  static auto Sample() {
    const auto line = TakePerformanceSample();
    constexpr std::string_view prefix = "PERF_SAMPLE ";
    EXPECT_TRUE(line.starts_with(prefix));
    EXPECT_LE(line.size(), 3072u);
    return base::JSONReader::ReadDict(
        std::string_view(line).substr(line.empty() ? 0 : prefix.size()),
        base::JSON_PARSE_RFC);
  }
};

TEST_F(PerformanceTest, MeasuresOnlyEchoedInputsWithDistinctPaint) {
  const auto key = now;
  InputSent(InputKind::kKey, key);
  Advance(10);
  InputSent(InputKind::kWheel, now);  // No echo for this event.
  Advance(10);
  ReceivedFrame(800, 600, 1);
  PaintedFrame("Cairo", 1);  // An unrelated frame must not complete the key.
  Advance(50);
  const auto first = now;
  ReceivedFrame(800, 600, 2);
  InputEcho(key, first, now);
  Advance(30);
  PaintedFrame("Cairo", 2);
  PaintedFrame("Cairo", 2);
  InputEcho(key, first, first);
  Advance(10);
  const auto click = now;
  InputSent(InputKind::kClick, click);
  Advance(25);
  const auto second = now;
  ReceivedFrame(800, 600, 3);
  Advance(35);
  PaintedFrame("Cairo", 3);
  Advance(50);  // Late stats must not add 50 ms to the measured latency.
  InputEcho(click, second, second);
  Advance(780);
  auto row = Sample();
  ASSERT_TRUE(row);
  EXPECT_EQ(row->FindInt("key_matched"), 1);
  EXPECT_EQ(row->FindInt("key_max_ms"), 100);
  EXPECT_EQ(row->FindInt("click_avg_ms"), 60);
  EXPECT_EQ(row->FindInt("wheel_sent"), 1);
  EXPECT_EQ(row->FindInt("wheel_matched"), 0);
  EXPECT_FALSE(row->contains("wheel_avg_ms"));
  EXPECT_EQ(row->FindInt("received"), 3);
  EXPECT_EQ(row->FindInt("painted"), 3);
  EXPECT_EQ(row->FindInt("render_max_ms"), 35);
  EXPECT_EQ(row->FindInt("interval_ms"), 1000);
  EXPECT_EQ(PeerSnapshot().find("key_"), std::string::npos);
  EXPECT_EQ(WireSnapshot().find("click_"), std::string::npos);
}

TEST_F(PerformanceTest, SeparatesLocalQueueAndReportedCaptureWait) {
  InputQueueDelay(true, 75);
  InputQueueDelay(true, 10);
  InputQueueDelay(false, 16);
  InputQueueDelay(false, 0xffffffffu);
  const auto key = now;
  InputSent(InputKind::kKey, key);
  Advance(80);
  ReceivedFrame(800, 600, 1);
  InputEcho(key, now, now, base::Milliseconds(35));
  Advance(10);
  PaintedFrame("Cairo", 1);
  auto first = Sample();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->FindInt("key_queue_max_ms"), 75);
  EXPECT_EQ(first->FindInt("mouse_queue_max_ms"), 16);
  EXPECT_EQ(first->FindInt("key_max_ms"), 90);
  EXPECT_EQ(first->FindInt("host_capture_wait_max_ms"), 35);
  const auto click = now;
  InputSent(InputKind::kClick, click);
  Advance(30);
  ReceivedFrame(800, 600, 2);
  InputEcho(click, now, now, base::Seconds(10));
  PaintedFrame("Cairo", 2);
  auto second = Sample();
  ASSERT_TRUE(second);
  EXPECT_FALSE(second->contains("key_queue_max_ms"));
  EXPECT_FALSE(second->contains("host_capture_wait_max_ms"));
  EXPECT_EQ(second->FindInt("click_max_ms"), 30);
  EXPECT_TRUE(
      MakeBundle(Read(), true, false).files.contains("performance.jsonl"));
}

TEST_F(PerformanceTest, DistinguishesAnIdleDesktopFromBlockedPaint) {
  ReceivedFrame(800, 600, 1);
  PaintedFrame("D3D11", 1);
  Advance(6000);
  ReceivedFrame(800, 600, 2);
  Advance(8);
  PaintedFrame("D3D11", 2);
  auto idle = Sample();
  ASSERT_TRUE(idle);
  EXPECT_EQ(idle->FindInt("receive_gap_ms"), 6000);
  EXPECT_EQ(idle->FindInt("paint_gap_ms"), 6008);
  EXPECT_EQ(idle->FindInt("paint_wait_ms"), 8);
  EXPECT_EQ(idle->FindInt("paint_stalls"), 0);

  Advance(50);
  const auto wheel = now;
  InputSent(InputKind::kWheel, wheel);
  Advance(50);
  ReceivedFrame(800, 600, 3);
  Advance(300);
  ReceivedFrame(800, 600, 4);
  InputEcho(wheel, now, now);
  Advance(100);
  auto blocked = Sample();
  ASSERT_TRUE(blocked);
  EXPECT_EQ(blocked->FindInt("paint_wait_ms"), 400);
  EXPECT_EQ(blocked->FindInt("paint_age_ms"), 500);
  EXPECT_EQ(blocked->FindInt("receive_age_ms"), 100);
  EXPECT_EQ(blocked->FindInt("wheel_echoed"), 1);
  EXPECT_EQ(blocked->FindInt("wheel_matched"), 0);
  Advance(50);
  PaintedFrame("D3D11", 4);
  Advance(950);
  auto recovered = Sample();
  ASSERT_TRUE(recovered);
  EXPECT_EQ(recovered->FindInt("paint_wait_ms"), 450);
  EXPECT_EQ(recovered->FindInt("paint_stalls"), 1);
  EXPECT_EQ(recovered->FindInt("render_max_ms"), 150);
  EXPECT_EQ(recovered->FindInt("wheel_max_ms"), 500);
  EXPECT_EQ(recovered->FindInt("wheel_sent"), 0);
  Advance(1000);
  auto after = Sample();
  ASSERT_TRUE(after);
  EXPECT_EQ(after->FindInt("paint_stalls"), 0);
  EXPECT_EQ(after->FindInt("paint_wait_ms"), 0);
  EXPECT_EQ(Read().performance_samples.size(), 4u);
}

TEST_F(PerformanceTest, IgnoresAmbiguousStaleOrCrossRouteEchoes) {
  Observe("ICE_SELECTED local=host remote=host transport=udp");
  const auto ambiguous = now;
  InputSent(InputKind::kMove, now);
  InputSent(InputKind::kClick, now);
  Advance(20);
  ReceivedFrame(640, 480, 1);
  InputEcho(ambiguous, now, now);
  PaintedFrame("Cairo", 1);
  auto row = Sample();
  ASSERT_TRUE(row);
  EXPECT_EQ(row->FindInt("click_matched"), 0);
  EXPECT_EQ(row->FindInt("move_matched"), 0);
  const auto old = now;
  InputSent(InputKind::kKey, old);
  Observe("ICE_SELECTED local=relay remote=host transport=tcp");
  Advance(10);
  const auto move = now;
  InputSent(InputKind::kMove, move);
  Advance(20);
  ReceivedFrame(640, 480, 2);
  InputEcho(old, now, now);
  InputEcho(move, now, now + base::Seconds(1));
  Advance(5);
  ReceivedFrame(640, 480, 3);
  InputEcho(move, move, now);  // Two frames in the candidate range.
  PaintedFrame("Cairo", 3);
  Advance(5);
  auto changed = Sample();
  ASSERT_TRUE(changed);
  EXPECT_EQ(changed->FindInt("move_matched"), 0);
  EXPECT_EQ(changed->FindInt("key_sent"), 1);
  EXPECT_EQ(changed->FindInt("key_matched"), 0);
  EXPECT_EQ(changed->FindInt("paint_gap_ms"), 0);
  ASSERT_TRUE(changed->FindString("route"));
  EXPECT_EQ(*changed->FindString("route"), "relay");
  Advance(60001);
  ReceivedFrame(640, 480, 4);
  InputEcho(move, now, now);
  PaintedFrame("Cairo", 4);
  auto late = Sample();
  ASSERT_TRUE(late);
  EXPECT_EQ(late->FindInt("move_matched"), 0);
}

TEST_F(PerformanceTest, PreservesFallbackTimingAndPeerReportAgeSeparately) {
  Begin(true);
  Observe("VIDEO_ENCODER codec=H264 backend=hardware");
  EncodedFrame(1500, 1680, 1050);
  Advance(1000);
  auto before = Sample();
  ASSERT_TRUE(before);
  EXPECT_FALSE(before->contains("encoder_fallback"));
  Advance(200);
  Observe("VIDEO_VEA_FALLBACK codec=H264 reason=configure");
  Advance(100);
  Observe("VIDEO_ENCODER_FALLBACK codec=H264 reason=keyframe-dropped");
  Observe("VIDEO_ENCODER codec=H264 backend=OpenH264");
  EncodedFrame(1800, 1680, 1050);
  Advance(700);
  auto row = Sample();
  ASSERT_TRUE(row);
  EXPECT_EQ(row->FindInt("elapsed_ms"), 2000);
  EXPECT_EQ(row->FindInt("encoded"), 1);
  ASSERT_TRUE(row->FindString("vea_fallback_age_ms"));
  EXPECT_EQ(*row->FindString("vea_fallback_age_ms"), "800");
  EXPECT_EQ(Read().fields.at("encoder_fallback_age_ms"), "700");
  const auto peer = PeerSnapshot();
  EXPECT_EQ(peer.find("vea_fallback"), std::string::npos);
  Observe("VIDEO_ENCODER_FALLBACK codec=H264 reason=timeout");
  EXPECT_EQ(Read().fields.at("encoder_fallback_count"), "2");
  EXPECT_EQ(Read().fields.at("encoder_fallback_age_ms"), "0");

  Begin(false);
  ReceivedFrame(1680, 1050, 1);
  ASSERT_TRUE(ImportPeer(peer));
  ASSERT_TRUE(ImportPeer(peer));
  Advance(850);
  auto viewer = Sample();
  ASSERT_TRUE(viewer);
  const auto snapshot = Read();
  EXPECT_EQ(snapshot.fields.at("peer_encoder_fallback_count"), "1");
  EXPECT_EQ(snapshot.fields.at("peer_encoder_fallback_age_ms"), "700");
  EXPECT_EQ(snapshot.fields.at("peer_age_ms"), "850");
  ASSERT_TRUE(viewer->FindString("peer_encoder_backend"));
  EXPECT_EQ(*viewer->FindString("peer_encoder_backend"), "OpenH264");
  ASSERT_TRUE(viewer->FindString("peer_encoder_fallback"));
  EXPECT_EQ(*viewer->FindString("peer_encoder_fallback"), "keyframe-dropped");
  ASSERT_TRUE(ImportPeer(
      R"({"schema":1,"encoder_fallback":"timeout","encoder_fallback_count":"-1","encoder_fallback_age_ms":"private","move_sent":"5"})"));
  const auto legacy = Read();
  EXPECT_EQ(legacy.fields.at("peer_encoder_fallback"), "timeout");
  EXPECT_FALSE(legacy.fields.contains("peer_encoder_fallback_count"));
  EXPECT_FALSE(legacy.fields.contains("peer_encoder_fallback_age_ms"));
  EXPECT_FALSE(legacy.fields.contains("peer_move_sent"));
  Begin(true);
  EXPECT_FALSE(Read().fields.contains("encoder_fallback_count"));
}

TEST_F(PerformanceTest, LauncherAndArchiveRejectUntrustedRowsAndRespectOptOut) {
  ReceivedFrame(1680, 1050, 1);
  Advance(1000);
  const auto wire = WireSnapshot();
  const auto row = TakePerformanceSample();
  ASSERT_FALSE(row.empty());
  const auto forged = row.substr(0, row.size() - 1) + R"(,"text":"private"})";
  Begin(true);
  EXPECT_FALSE(Import(row));
  Begin(false);
  ASSERT_TRUE(Import(wire));
  EXPECT_FALSE(Import(forged));
  EXPECT_FALSE(Import("PERF_SAMPLE " + std::string(4096, 'x')));
  EXPECT_FALSE(Import(R"(PERF_SAMPLE {"schema":1,"host":false})"));
  ASSERT_TRUE(Import(row));
  Advance(6000);
  End(true);
  EXPECT_FALSE(Import(row));
  auto frozen = Read();
  ASSERT_EQ(frozen.performance_samples.size(), 1u);
  const auto json = frozen.performance_samples.front().json;
  frozen.performance_samples.push_back(
      {frozen.captured_ms,
       forged.substr(std::string_view("PERF_SAMPLE ").size())});
  frozen.performance_samples.push_back({frozen.captured_ms - 60001, json});
  frozen.performance_samples.push_back({frozen.captured_ms + 1, json});
  const auto bundle = MakeBundle(frozen, true, false);
  constexpr char name[] = "performance.jsonl";
  ASSERT_TRUE(bundle.files.contains(name));
  EXPECT_EQ(bundle.files.at(name), json + "\n");
  EXPECT_EQ(bundle.Preview().find("private"), std::string::npos);
  EXPECT_FALSE(MakeBundle(frozen, false, true).files.contains(name));
  EXPECT_FALSE(MakeBundle(frozen, false, false).files.contains(name));
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.CreateUniqueTempDir());
  const auto zip = dir.GetPath().AppendASCII("diagnostics.zip");
  ASSERT_TRUE(SaveZip(bundle, zip));
  const auto dest = dir.GetPath().AppendASCII("out");
  ASSERT_TRUE(zip::Unzip(zip, dest));
  std::string content;
  ASSERT_TRUE(base::ReadFileToString(dest.AppendASCII(name), &content));
  EXPECT_EQ(content, bundle.files.at(name));
}

TEST_F(PerformanceTest, IdleExportRetainsTheSlowResponseAndRecovery) {
  // Reproduce stopping work to open diagnostics. The usual 5 s rates have
  // already fallen to zero when the user takes the snapshot.
  Observe("ICE_SELECTED local=relay remote=host transport=tcp");
  ASSERT_TRUE(ImportPeer(R"({"schema":1,"encoder_backend":"hardware"})"));
  ReceivedFrame(1680, 1050, 1);
  PaintedFrame("D3D11", 1);
  Advance(1000);
  ASSERT_FALSE(TakePerformanceSample().empty());

  const auto key = now;
  InputSent(InputKind::kKey, key);
  Advance(100);
  ASSERT_TRUE(ImportPeer(
      R"({"schema":1,"encoder_backend":"OpenH264","encoder_fallback":"keyframe-dropped",)"
      R"("encoder_fallback_count":"1","encoder_fallback_age_ms":"50"})"));
  Advance(120);
  ReceivedFrame(1680, 1050, 2);
  InputEcho(key, now, now);
  Advance(300);
  PaintedFrame("D3D11", 2);
  Advance(480);
  ASSERT_FALSE(TakePerformanceSample().empty());

  const auto click = now;
  InputSent(InputKind::kClick, click);
  Advance(80);
  ReceivedFrame(1680, 1050, 3);
  InputEcho(click, now, now);
  PaintedFrame("D3D11", 3);
  Advance(920);
  ASSERT_FALSE(TakePerformanceSample().empty());
  for (int i = 0; i < 6; ++i) {
    Advance(1000);
    ASSERT_FALSE(TakePerformanceSample().empty());
  }
  const auto snapshot = Read();
  EXPECT_EQ(snapshot.fields.at("paint_fps"), "0");
  EXPECT_EQ(snapshot.fields.at("receive_fps"), "0");
  const auto bundle = MakeBundle(snapshot, true, false);
  ASSERT_TRUE(bundle.files.contains("performance.jsonl"));
  const auto& content = bundle.files.at("performance.jsonl");
  const auto lines = base::SplitStringPiece(
      content, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  ASSERT_EQ(lines.size(), 9u);
  auto before = base::JSONReader::ReadDict(lines[0], base::JSON_PARSE_RFC);
  auto slow = base::JSONReader::ReadDict(lines[1], base::JSON_PARSE_RFC);
  auto after = base::JSONReader::ReadDict(lines[2], base::JSON_PARSE_RFC);
  ASSERT_TRUE(before && slow && after);
  ASSERT_TRUE(before->FindString("peer_encoder_backend"));
  EXPECT_EQ(*before->FindString("peer_encoder_backend"), "hardware");
  EXPECT_EQ(slow->FindInt("key_max_ms"), 520);
  EXPECT_EQ(slow->FindInt("paint_stalls"), 1);
  ASSERT_TRUE(slow->FindString("peer_encoder_fallback"));
  EXPECT_EQ(*slow->FindString("peer_encoder_fallback"), "keyframe-dropped");
  EXPECT_EQ(after->FindInt("click_max_ms"), 80);
  EXPECT_EQ(after->FindInt("paint_stalls"), 0);
}

TEST_F(PerformanceTest, BoundsHistoryAndFreezesPartialIntervalOnExit) {
  Advance(1000);
  EXPECT_TRUE(TakePerformanceSample().empty());
  ReceivedFrame(800, 600, 1);
  for (int i = 0; i < 65; ++i) {
    Advance(1000);
    ASSERT_FALSE(TakePerformanceSample().empty());
  }
  EXPECT_EQ(Read().performance_samples.size(), 60u);
  const auto move = now;
  InputSent(InputKind::kMove, now);
  Advance(50);
  ReceivedFrame(800, 600, 2);
  InputEcho(move, now, now);
  Advance(25);
  PaintedFrame("Cairo", 2);
  const auto preview = Read();
  Advance(25);
  End(true);
  Advance(65000);
  const auto frozen = Read();
  ASSERT_EQ(frozen.performance_samples.size(), 60u);
  auto last = base::JSONReader::ReadDict(frozen.performance_samples.back().json,
                                         base::JSON_PARSE_RFC);
  ASSERT_TRUE(last);
  EXPECT_EQ(last->FindInt("interval_ms"), 100);
  EXPECT_EQ(last->FindInt("move_max_ms"), 75);
  EXPECT_NE(preview.performance_samples.back().json,
            frozen.performance_samples.back().json);
  EXPECT_TRUE(TakePerformanceSample().empty());
  Begin(false);
  EXPECT_TRUE(Read().performance_samples.empty());
}
}  // namespace
}  // namespace remote_desktop::diagnostics
