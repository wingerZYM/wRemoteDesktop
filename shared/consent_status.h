#pragma once

#include <array>
#include <string>
#include <string_view>

namespace remote_desktop {

// A one-way, informational FTL stanza, scoped to this support session's peer.
// Older clients ignore the extension. It never authorizes a connection.
inline constexpr char kConsentReceipt[] =
    "<receipt xmlns='urn:wrd:consent:1'/>";
enum class ConsentStatus {
  kWaiting,
  kAccepted,
  kDeclined,
  kTimeout,
  kNoDesktop,
  kPermissionsRequired,
  kDialogFailed
};
inline constexpr std::array<std::string_view, 7> kConsentCodes = {
    "CONSENT_REQUIRED", "CONSENT_ACCEPTED", "CONSENT_DECLINED",
    "CONSENT_TIMEOUT",  "NO_DESKTOP",       "PERMISSIONS_REQUIRED",
    "CONSENT_ERROR"};

inline std::string_view ConsentCode(ConsentStatus status) {
  return kConsentCodes[static_cast<unsigned>(status)];
}
inline std::string ConsentStanza(ConsentStatus status) {
  return "<status xmlns='urn:wrd:consent:1'>" +
         std::string(ConsentCode(status)) + "</status>";
}
inline std::string_view ReadConsentStanza(std::string_view stanza) {
  constexpr std::string_view prefix = "<status xmlns='urn:wrd:consent:1'>";
  constexpr std::string_view suffix = "</status>";
  if (!stanza.starts_with(prefix) || !stanza.ends_with(suffix)) {
    return {};
  }
  stanza.remove_prefix(prefix.size());
  stanza.remove_suffix(suffix.size());
  for (auto code : kConsentCodes) {
    if (stanza == code) {
      return code;
    }
  }
  return {};
}
}  // namespace remote_desktop
