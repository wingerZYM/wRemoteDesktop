#include "remote_desktop/shared/invitation.h"

#include <algorithm>
#include <charconv>
#include <memory>
#include <utility>

namespace remote_desktop {
namespace {

std::vector<std::string_view> Split(std::string_view text, char separator) {
  std::vector<std::string_view> fields;
  for (;;) {
    const size_t end = text.find(separator);
    fields.push_back(text.substr(0, end));
    if (end == std::string_view::npos)
      return fields;
    text.remove_prefix(end + 1);
  }
}

bool Decimal(std::string_view field, int& value) {
  if (field.empty())
    return false;
  const char* end = std::to_address(field.end());
  const auto result = std::from_chars(field.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end;
}

// RDI1 uses canonical dotted decimal. Alternative IPv4 spellings would change
// the address used for the TLS name and pin checks.
bool IsCanonicalIPv4(std::string_view address) {
  const auto octets = Split(address, '.');
  if (octets.size() != 4 || address == "0.0.0.0")
    return false;
  for (size_t i = 0; i < octets.size(); ++i) {
    const auto part = octets[i];
    int value;
    if (part.empty() || part.front() < '0' || part.front() > '9' ||
        (part.size() > 1 && part.front() == '0') || !Decimal(part, value) ||
        value > 255 || (i == 0 && value >= 224))
      return false;
  }
  return true;
}

bool IsDigit(char c) {
  return c >= '0' && c <= '9';
}

bool IsBase64Url(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || IsDigit(c) ||
         c == '-' || c == '_';
}

}  // namespace

Invitation::Invitation() = default;
Invitation::Invitation(std::vector<std::string> addresses, int port,
                       std::string pin, std::string token, std::string code,
                       ServerTrust trust)
    : addresses(std::move(addresses)), port(port), pin(std::move(pin)),
      token(std::move(token)), code(std::move(code)), trust(trust) {}
Invitation::Invitation(const Invitation&) = default;
Invitation::Invitation(Invitation&&) noexcept = default;
Invitation& Invitation::operator=(const Invitation&) = default;
Invitation& Invitation::operator=(Invitation&&) noexcept = default;
Invitation::~Invitation() = default;

bool IsValidServiceHost(std::string_view host) {
  if (host.empty() || host.size() > 253)
    return false;
  if (IsCanonicalIPv4(host))
    return true;

  const auto labels = Split(host, '.');
  for (const auto label : labels) {
    if (label.empty() || label.size() > 63 || label.front() == '-' ||
        label.back() == '-' || !std::ranges::all_of(label, [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 IsDigit(c) || c == '-';
        }))
      return false;
  }
  // URL parsers treat a numeric final label as an IPv4 number. Never let
  // DNS validation admit a noncanonical IPv4 representation.
  auto last = labels.back();
  if (last.starts_with("0x") || last.starts_with("0X")) {
    return !std::ranges::all_of(last.substr(2), [](char c) {
      return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
  }
  return !std::ranges::all_of(last, IsDigit);
}

bool IsHostGrant(std::string_view token) {
  return token.size() == 64 &&
         token.find_first_not_of("0123456789abcdef") == token.npos;
}

bool IsSupportCode(std::string_view text) {
  return text.size() == 12 && std::ranges::all_of(text, IsDigit);
}

std::string DisplaySupportCode(std::string_view code) {
  std::string text(code);
  if (IsSupportCode(code)) {
    text.insert(8, " ");
    text.insert(4, " ");
  }
  return text;
}

std::string NormalizeSupportCode(std::string_view input) {
  if (input.size() == 14 && input[4] == ' ' && input[9] == ' ') {
    std::string digits(input);
    digits.erase(9, 1);
    digits.erase(4, 1);
    if (IsSupportCode(digits))
      return digits;
  }
  return std::string(input);
}

std::string Invitation::ServiceProfile() const {
  std::string text = trust == ServerTrust::kPublicPki ? "RDS2|" : "RDS1|";
  for (size_t i = 0; i < addresses.size(); ++i) {
    if (i)
      text += ',';
    text += addresses[i];
  }
  return text + "|" + std::to_string(port) + "|" + (trust == ServerTrust::kPublicPki ? "pki" : pin);
}

std::string Invitation::Encode() const {
  return "RDI" + ServiceProfile().substr(3) + "|" + token + "|" + code;
}

static std::optional<Invitation> ParseFields(std::string_view text, bool service) {
  if (text.size() > 512)
    return {};
  constexpr std::string_view whitespace = " \t\n\v\f\r";
  const size_t first = text.find_first_not_of(whitespace);
  if (first == std::string_view::npos)
    return {};
  text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
  const auto fields = Split(text, '|');
  const bool pki = fields[0] == (service ? "RDS2" : "RDI2");
  if (fields.size() != (service ? 4u : 6u) || (!pki && fields[0] != (service ? "RDS1" : "RDI1")))
    return {};

  Invitation invite;
  auto port_text = fields[2];
  // The original Chromium StringToInt parser accepts a leading plus and zeros.
  if (port_text.starts_with('+'))
    port_text.remove_prefix(1);
  if (!Decimal(port_text, invite.port) || invite.port < 1 || invite.port > 65535)
    return {};
  if (pki ? fields[3] != "pki" :
      (fields[3].size() != 43 || !std::ranges::all_of(fields[3], IsBase64Url)))
    return {};

  const auto addresses = Split(fields[1], ',');
  if (addresses.size() > 8 || !std::ranges::all_of(addresses, IsValidServiceHost))
    return {};
  invite.addresses.assign(addresses.begin(), addresses.end());
  if (pki)
    invite.trust = ServerTrust::kPublicPki;
  else
    invite.pin = fields[3];
  if (!service) {
    if (fields[4].size() != 22 || !std::ranges::all_of(fields[4], IsBase64Url) || !IsSupportCode(fields[5]))
      return {};
    invite.token = fields[4];
    invite.code = fields[5];
  }
  return invite;
}

std::optional<Invitation> Invitation::Parse(std::string_view text) {
  return ParseFields(text, false);
}
std::optional<Invitation> Invitation::FromPublicEndpoint(std::string_view endpoint) {
  const size_t colon = endpoint.find(':');
  const auto host = endpoint.substr(0, colon);
  if (!IsValidServiceHost(host))
    return std::nullopt;
  int port = 443;
  if (colon != endpoint.npos &&
      (!Decimal(endpoint.substr(colon + 1), port) || port < 1 || port > 65535))
    return std::nullopt;
  return Invitation{{std::string(host)}, port, {}, {}, {}, ServerTrust::kPublicPki};
}

std::optional<Invitation> Invitation::ParseService(std::string_view text) {
  return ParseFields(text, true);
}
}  // namespace remote_desktop
