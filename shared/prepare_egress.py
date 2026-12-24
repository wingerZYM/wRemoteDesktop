"""Observe successful primary video payloads in the standalone Host."""
from pathlib import Path
import sys


source, output = map(Path, sys.argv[1:])
text = source.read_text(encoding="utf-8")
anchor = "  const bool send_success = SendPacketToNetwork(*packet, options, pacing_info);"
if text.count(anchor) != 1:
    raise ValueError("Review WebRTC RTP egress and packet classification")
text = text.replace(anchor, anchor + """
  if (send_success && packet->packet_type() == RtpPacketMediaType::kVideo &&
      remote_desktop::H264Observation::Enabled()) {
    remote_desktop::H264Observation::Primary(
        packet->Ssrc(), packet->Timestamp(), packet->is_first_packet_of_frame(),
        packet->payload_size());
  }""")
# M138 uses pointer arithmetic here. The local target uses checked iterators.
text = text.replace("&packet->payload()[0] + 1,", "std::next(packet->payload().begin()),")
text = text.replace("&packet->payload()[0] + packet->payload_size(),",
                    "packet->payload().end(),")
output.write_text('#include <iterator>\n'
                  '#include "remote_desktop/shared/h264_observation.h"\n' + text,
                  encoding="utf-8")
