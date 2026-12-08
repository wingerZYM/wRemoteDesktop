#include "remote_desktop/viewer/linux/codec/h264_dpb.h"

#include <bit>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "media/parsers/h264_level_limits.h"
#include "media/parsers/h264_parser.h"
#include "third_party/webrtc/common_video/h264/h264_common.h"

namespace remote_desktop {
namespace {
const media::H264SPS* ParseSps(base::span<const uint8_t> annex_b,
                               media::H264Parser& parser) {
  parser.SetStream(annex_b.data(), annex_b.size());
  media::H264NALU nalu;
  int id;
  if (parser.AdvanceToNextNALU(&nalu) != media::H264Parser::kOk ||
      nalu.nal_unit_type != media::H264NALU::kSPS ||
      parser.ParseSPS(&id) != media::H264Parser::kOk) {
    return nullptr;
  }
  return parser.GetSPS(id);
}

// GStreamer's VA decoder can retain the last picture when every slot in the
// decoded picture buffer holds a reference. Give it one spare output slot if
// the H.264 level permits it. This is only a local decoder allocation hint.
bool ReserveOutputSlot(base::span<const uint8_t> annex_b,
                       base::span<const uint8_t> payload,
                       webrtc::Buffer& replacement) {
  media::H264Parser parser;
  const auto* sps = ParseSps(annex_b, parser);
  if (!sps || sps->profile_idc != media::H264SPS::kProfileIDCMain ||
      !sps->frame_mbs_only_flag || !sps->bitstream_restriction_flag ||
      sps->max_num_reorder_frames != 0 ||
      sps->max_dec_frame_buffering != sps->max_num_ref_frames ||
      sps->max_num_ref_frames < 1 || sps->max_num_ref_frames >= 16) {
    return false;
  }
  const uint32_t slots = sps->max_num_ref_frames + 1;
  const int64_t width = int64_t{sps->pic_width_in_mbs_minus1} + 1;
  const int64_t height = int64_t{sps->pic_height_in_map_units_minus1} + 1;
  const uint32_t limit = media::H264LevelToMaxDpbMbs(sps->GetIndicatedLevel());
  if (width <= 0 || height <= 0 || width > limit / slots / height) {
    return false;
  }

  // In a Main SPS with bitstream restrictions, max_dec_frame_buffering is
  // the final ue(v) before rbsp_trailing_bits. Preserve all earlier bits
  // (including color, timing, HRD and crop fields) and the original NAL header.
  auto rbsp = webrtc::H264::ParseRbsp(payload.data(), payload.size());
  while (!rbsp.empty() && rbsp.back() == 0) {
    rbsp.pop_back();
  }
  if (rbsp.empty()) {
    return false;
  }
  const size_t stop_bit = rbsp.size() * 8 - 1 - std::countr_zero(rbsp.back());
  const size_t field_bits = 2 * std::bit_width(slots) - 1;
  if (stop_bit < field_bits) {
    return false;
  }
  const size_t start = stop_bit - field_bits;
  // Encode ue(slots) and the stop bit after the original byte prefix.
  // With at most 16 slots the whole suffix fits in three bytes.
  const unsigned prefix_bits = start % 8;
  uint32_t suffix = rbsp[start / 8] >> (8 - prefix_bits);
  const unsigned value_bits = 2 * std::bit_width(slots + 1) - 1;
  suffix = (suffix << value_bits) | (slots + 1);
  suffix = (suffix << 1) | 1;
  const unsigned total_bits = prefix_bits + value_bits + 1;
  const unsigned padding = (8 - total_bits % 8) % 8;
  suffix <<= padding;
  rbsp.resize(start / 8);
  for (int shift = static_cast<int>(total_bits + padding) - 8; shift >= 0;
       shift -= 8) {
    rbsp.push_back(static_cast<uint8_t>(suffix >> shift));
  }
  // Reparse the result before using it. Malformed or extended input keeps the
  // original parameter set if the intended field could not be verified.
  replacement.AppendData(annex_b.first(annex_b.size() - payload.size()));
  webrtc::H264::WriteRbsp(rbsp.data(), rbsp.size(), &replacement);
  media::H264Parser check;
  const auto* verified = ParseSps(base::span(replacement), check);
  media::H264SPS expected = *sps;
  expected.max_dec_frame_buffering = static_cast<int>(slots);
  return verified && *verified == expected;
}
}  // namespace

webrtc::scoped_refptr<webrtc::EncodedImageBufferInterface>
PrepareVaH264Keyframe(const webrtc::EncodedImage& image) {
  // SAFETY: EncodedImage owns the buffer and bounds its payload size.
  const auto bytes = UNSAFE_BUFFERS(base::span(image.data(), image.size()));
  webrtc::Buffer output;
  size_t copied = 0;
  for (const auto& nalu :
       webrtc::H264::FindNaluIndices({bytes.data(), bytes.size()})) {
    if (nalu.payload_size <= 1 || nalu.payload_size > 4096 ||
        webrtc::H264::ParseNaluType(bytes[nalu.payload_start_offset]) !=
            webrtc::H264::kSps) {
      continue;
    }
    const size_t end = nalu.payload_start_offset + nalu.payload_size;
    webrtc::Buffer replacement;
    if (ReserveOutputSlot(
            bytes.subspan(nalu.start_offset, end - nalu.start_offset),
            bytes.subspan(nalu.payload_start_offset + 1, nalu.payload_size - 1),
            replacement)) {
      output.AppendData(bytes.subspan(copied, nalu.start_offset - copied));
      output.AppendData(replacement);
      copied = end;
    }
  }
  if (!copied) {
    return nullptr;
  }
  output.AppendData(bytes.subspan(copied));
  return webrtc::EncodedImageBuffer::Create(std::move(output));
}
}  // namespace remote_desktop
