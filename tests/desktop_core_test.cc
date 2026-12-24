#include <cstdio>
#include <string>
#include <utility>
#include "testing/gtest/include/gtest/gtest.h"

#include "remote_desktop/shared/invitation.h"
#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/viewer/viewport.h"

namespace {
using remote_desktop::VideoRates;
using remote_desktop::VideoSendRates;
constexpr int kLegacy = remote_desktop::kLegacyVideoMinBps;

// Direct, UDP, legacy Viewer, asymmetric TCP, lower server and viewport caps.
static_assert(VideoSendRates(false, "tcp", 2000, kLegacy, {}) ==
              VideoRates{kLegacy, 100000000, 0});
static_assert(VideoSendRates(true, "udp", 0, kLegacy, {}) ==
              VideoRates{kLegacy, 12000000, 0});
static_assert(VideoSendRates(true, "tcp", 12000, kLegacy, {}) ==
              VideoRates{0, 5500000, 3000000});
static_assert(VideoSendRates(false, "udp", 0, kLegacy, 2000000) ==
              VideoRates{0, 2000000, 0});
static_assert(VideoSendRates(true, "udp", 12000, 0, 2000000) ==
              VideoRates{0, 2000000, 2000000});
static_assert(VideoSendRates(true, "udp", 12000, 0, 5500000) ==
              VideoRates{0, 5500000, 3000000});
static_assert(VideoSendRates(true, "tls", 1500, kLegacy, {}) ==
              VideoRates{0, 1500000, 1500000});
static_assert(VideoSendRates(true, "ssltcp", 12000, 0, 900000) ==
              VideoRates{0, 900000, 900000});
static_assert(VideoSendRates(true, "udp", 5000, kLegacy, {}) ==
              VideoRates{0, 5000000, 0});
}  // namespace

TEST(VideoRouteTest, PeerReflexiveHostHonorsViewerTurnLimit) {
  // The Viewer uses a TCP/TLS allocation. The Host only sees host/prflx UDP.
  EXPECT_EQ(VideoSendRates(false, "udp", 3200, 0, 5500000),
            (VideoRates{0, 3200000, 3000000}));
  EXPECT_EQ(VideoSendRates(false, "udp", 1575, 0, 2000000),
            (VideoRates{0, 1575000, 1575000}));
  EXPECT_EQ(VideoSendRates(false, "udp", 3200, 0, 2000000),
            (VideoRates{0, 2000000, 2000000}));
}

TEST(VideoRouteTest, ViewerAdvertisesOnlyApplicableLimits) {
  using remote_desktop::ViewerReceiveLimit;
  EXPECT_EQ(ViewerReceiveLimit(true, false, 3200, 0), 3200000);
  EXPECT_EQ(ViewerReceiveLimit(true, true, 3200, 0), 3200000);
  EXPECT_EQ(ViewerReceiveLimit(true, true, 12000, 0), 5500000);
  EXPECT_EQ(ViewerReceiveLimit(true, true, 3200, 2000000), 2000000);
  EXPECT_EQ(ViewerReceiveLimit(false, false, 3200, 5000000), 5000000);
  EXPECT_EQ(ViewerReceiveLimit(false, false, 3200, 0), 0);
}

TEST(VideoRouteTest, DirectPreferencesClearRelayLimit) {
  EXPECT_EQ(VideoSendRates(false, "udp", 3200, kLegacy, 5000000),
            (VideoRates{0, 5000000, 0}));
  EXPECT_EQ(VideoSendRates(false, "udp", 3200, kLegacy, {}),
            (VideoRates{kLegacy, 100000000, 0}));
  EXPECT_EQ(VideoSendRates(true, "tls", 3200, kLegacy, {}),
            (VideoRates{0, 3200000, 3000000}));
}

TEST(InvitationTest, ParseAndValidate) {
  const remote_desktop::Invitation sample{{"192.168.1.7", "127.0.0.1"},
                                          23456,
                                          std::string(43, 'a'),
                                          std::string(22, 'b'),
                                          "012345678901"};
  const std::string wire = sample.Encode();
  const auto decoded = remote_desktop::Invitation::Parse(" \t" + wire + "\r\n");
  ASSERT_FALSE(!wire.starts_with("RDI1|") || !decoded ||
               decoded->Encode() != wire ||
               decoded->addresses != sample.addresses);
  const auto profile =
      remote_desktop::Invitation::ParseService(sample.ServiceProfile() + "\n");
  ASSERT_FALSE(!sample.ServiceProfile().starts_with("RDS1|") || !profile ||
               profile->addresses != sample.addresses ||
               profile->port != sample.port || profile->pin != sample.pin ||
               !profile->token.empty() || !profile->code.empty() ||
               remote_desktop::Invitation::ParseService(wire) ||
               remote_desktop::Invitation::Parse(sample.ServiceProfile()) ||
               !remote_desktop::IsSupportCode(sample.code) ||
               remote_desktop::IsSupportCode("12345") ||
               remote_desktop::IsSupportCode("00000000000x"));
  const auto prefix = wire.find("|23456|");
  auto port_case = [&](const char* field) {
    auto input = wire;
    input.replace(prefix + 1, 5, field);
    return remote_desktop::Invitation::Parse(input);
  };
  ASSERT_FALSE(!port_case("+023456") || !port_case("65535") ||
               !port_case("1") || port_case("0") || port_case("65536") ||
               port_case(" 23456") || port_case("-1") || port_case("+") ||
               port_case("12x"));
  for (const char* invalid : {"0.0.0.0", "224.0.0.1", "::1", "127.1",
                              "01.2.3.4", "1.2.3.256", "1.2.3.-0", ""}) {
    auto other = sample;
    other.addresses = {invalid};
    ASSERT_FALSE(remote_desktop::Invitation::Parse(other.Encode()));
  }
  ASSERT_FALSE(remote_desktop::Invitation::Parse(wire + "x") ||
               remote_desktop::Invitation::Parse("RDI2" + wire.substr(4)));
  auto invalid_secret = sample;
  invalid_secret.pin[0] = '+';
  ASSERT_FALSE(remote_desktop::Invitation::Parse(invalid_secret.Encode()));
  invalid_secret = sample;
  invalid_secret.token.pop_back();
  ASSERT_FALSE(remote_desktop::Invitation::Parse(invalid_secret.Encode()));
  invalid_secret = sample;
  invalid_secret.addresses.assign(9, "127.0.0.1");
  ASSERT_FALSE(remote_desktop::Invitation::Parse(invalid_secret.Encode()));
  for (const std::string& host :
       {std::string("signaling.example.test"), std::string("LOCALHOST"),
        std::string(63, 'a') + ".example"}) {
    auto other = sample;
    other.addresses = {host};
    ASSERT_FALSE(
        !remote_desktop::Invitation::ParseService(other.ServiceProfile()) ||
        !remote_desktop::Invitation::Parse(other.Encode()));
  }
  for (const char* host :
       {"a..test", "-a.test", "a-.test", "host:443", "user@host", "a/b",
        "a.123", "0x7f000001", "0x7f.0x0.0x0.0x1", "*.test"}) {
    ASSERT_FALSE(remote_desktop::IsValidServiceHost(host));
  }
  ASSERT_FALSE(
      remote_desktop::IsValidServiceHost(std::string(64, 'a') + ".test"));
  using remote_desktop::Invitation;
  for (const auto& [endpoint, profile_text] :
       {std::pair{"rd.example", "RDS2|rd.example|443|pki"},
        std::pair{"rd.example:8443", "RDS2|rd.example|8443|pki"},
        std::pair{"127.0.0.1:65535", "RDS2|127.0.0.1|65535|pki"}}) {
    const auto service = Invitation::FromPublicEndpoint(endpoint);
    ASSERT_FALSE(!service || service->ServiceProfile() != profile_text);
  }
  for (const char* endpoint :
       {"", ":443", "rd.example:", "rd.example:0", "rd.example:65536",
        "rd.example:443/foo", "rd.example:4:43", "https://rd.example",
        "user@rd.example", "rd.example,other", "rd.example|443|pki"}) {
    ASSERT_FALSE(Invitation::FromPublicEndpoint(endpoint));
  }
  auto pki = sample;
  pki.trust = remote_desktop::ServerTrust::kPublicPki;
  pki.pin.clear();
  auto public_profile =
      remote_desktop::Invitation::ParseService(pki.ServiceProfile());
  auto public_invite = remote_desktop::Invitation::Parse(pki.Encode());
  ASSERT_FALSE(
      !public_profile || public_profile->trust != pki.trust || !public_invite ||
      public_invite->Encode() != pki.Encode() ||
      remote_desktop::Invitation::ParseService("RDS1|rd.test|443|pki") ||
      remote_desktop::Invitation::ParseService("RDS2|rd.test|443|"));
}

TEST(ViewportTest, LetterboxingAndFractionalCoordinates) {
  auto fits = [](remote_desktop::VideoRect rect, double x, double y,
                 double width, double height) {
    return rect.x == x && rect.y == y && rect.width == width &&
           rect.height == height;
  };
  using remote_desktop::FitVideo;
  using remote_desktop::FractionalPosition;
  ASSERT_FALSE(
      !fits(FitVideo(800, 600, 1920, 1080), 0, 75, 800, 450) ||
      !fits(FitVideo(600, 800, 1080, 1920), 75, 0, 450, 800) ||
      !fits(FitVideo(1600, 1000, 1280, 720), 0, 50, 1600, 900) ||
      !fits(FitVideo(1000, 600, 300, 400), 275, 0, 450, 600) ||
      !fits(FitVideo(960, 540, 1920, 1080, 2), 0, 0, 960, 540) ||
      !fits(FitVideo(1440, 900, 1920, 1080, 2), 0, 45, 1440, 810) ||
      !fits(FitVideo(600, 400, 1280, 720, 2), 0, 31, 600, 337.5) ||
      !fits(FitVideo(640.5, 400, 1281, 721, 2), 0, 19.5, 640.5, 360.5) ||
      FitVideo(0, 100, 80, 60).width != 0 ||
      FractionalPosition(-1, 75, 450) != 0 ||
      FractionalPosition(524, 75, 450) != 1 ||
      FractionalPosition(75, 75, 1) != 0 ||
      FractionalPosition(854.5, 45, 810, 2) != 1);
}
