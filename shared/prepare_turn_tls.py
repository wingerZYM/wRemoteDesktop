"""Generate a TURN-only Chromium TLS socket with the RFC 7443 ALPN offer."""
from pathlib import Path
import sys


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Review upstream TURN TLS integration: {old}")
    return text.replace(old, new)


header, source, out_header, out_source = map(Path, sys.argv[1:])
# Chromium's public SSLConfig only represents HTTP-family ALPN values. Keep
# its certificate verifier, async I/O and TLS defaults in a separate type so
# that ordinary HTTPS uses the original socket without any TURN-specific code.
name = "TurnSSLClientSocket"
original = "SSLClientSocketImpl"
h = header.read_text(encoding="utf-8")
h = h.replace("class NET_EXPORT_PRIVATE " + original, "class " + original)
h = replace_once(h, "class " + original, "class " + name)
h = h.replace(original, name)
h = h.replace("NET_SOCKET_SSL_CLIENT_SOCKET_IMPL_H_",
              "REMOTE_DESKTOP_SHARED_TURN_SSL_CLIENT_SOCKET_H_")

cc = source.read_text(encoding="utf-8").replace(original, name)
cc = replace_once(cc, '"net/socket/ssl_client_socket_impl.h"',
                  '"remote_desktop/shared/turn_ssl_client_socket.h"')
# Keep Chromium's TLS setup intact. An upstream default that starts offering
# HTTP protocols must fail before connecting rather than route TURN to HTTPS.
anchor = "  SSL_enable_signed_cert_timestamps(ssl_.get());"
turn_alpn = r"""  // RFC 7443. BoringSSL expects a length-prefixed protocol list.
  static constexpr uint8_t kTurnAlpn[] = "\x09stun.turn";
  if (!ssl_config_.alpn_protos.empty() ||
      SSL_set_alpn_protos(ssl_.get(), kTurnAlpn, sizeof(kTurnAlpn) - 1) != 0) {
    return ERR_UNEXPECTED;
  }

"""
cc = replace_once(cc, anchor, turn_alpn + anchor)
out_header.parent.mkdir(parents=True, exist_ok=True)
out_header.write_text(h, encoding="utf-8")
out_source.write_text(cc, encoding="utf-8")
