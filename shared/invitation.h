#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote_desktop {

inline constexpr int kSupportCodeLifetimeSeconds = 300;

// Client switches that select the signaling service for a support code.
inline constexpr char kSignalingServerSwitch[] = "signaling-server";
inline constexpr char kSignalingConfigSwitch[] = "signaling-config";

bool IsValidServiceHost(std::string_view host);
bool IsHostGrant(std::string_view token);
bool IsSupportCode(std::string_view text);
// Group codes for display only. Full invitations and wire codes stay intact.
std::string DisplaySupportCode(std::string_view code);
std::string NormalizeSupportCode(std::string_view input);

enum class ServerTrust { kPinned, kPublicPki };

struct Invitation {
  Invitation();
  Invitation(std::vector<std::string> addresses, int port, std::string pin,
             std::string token, std::string code,
             ServerTrust trust = ServerTrust::kPinned);
  Invitation(const Invitation&);
  Invitation(Invitation&&) noexcept;
  Invitation& operator=(const Invitation&);
  Invitation& operator=(Invitation&&) noexcept;
  ~Invitation();

  std::vector<std::string> addresses;
  int port = 0;
  std::string pin, token, code;
  ServerTrust trust = ServerTrust::kPinned;
  std::string ServiceProfile() const;
  static std::optional<Invitation> FromPublicEndpoint(std::string_view endpoint);
  static std::optional<Invitation> ParseService(std::string_view text);
  std::string Encode() const;
  static std::optional<Invitation> Parse(std::string_view text);
};

}  // namespace remote_desktop
