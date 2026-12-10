#include "remote_desktop/shared/diagnostics.h"

#include <cstdio>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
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
  auto wire = ds::WireSnapshot();
  CHECK_LE(wire.size(), 3072u);
  ds::Begin(true);
  CHECK(ds::Import(wire));
  CHECK_EQ(ds::Read().fields.at("width"), "640");
  CHECK_EQ(ds::Read().fields.at("state"), "STARTING");
  puts(
      "PASS diagnostics privacy, peer schema, fallback, lifecycle, IPC and ZIP "
      "preview");
}
