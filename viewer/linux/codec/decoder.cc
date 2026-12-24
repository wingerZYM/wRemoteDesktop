#include "remote_desktop/viewer/linux/codec/decoder.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video-frame.h>

#include <algorithm>
#include <deque>
#include <string>

#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "remote_desktop/shared/linux/gstreamer/gst_stubs.h"
#include "remote_desktop/shared/linux/gstreamer/runtime.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "remote_desktop/viewer/linux/codec/h264_dpb.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "third_party/webrtc/api/video/i420_buffer.h"
#include "third_party/webrtc/api/video_codecs/video_decoder_software_fallback_wrapper.h"
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"

namespace remote_desktop {
namespace {
using webrtc::I420Buffer;
using webrtc::VideoDecoder;
using webrtc::VideoFrameType;

bool HasH264Software() {
  // Single-threaded libav delivers the first picture of a static desktop
  // immediately. openh264dec may retain it until another access unit arrives.
  return HasGStreamerElement("avdec_h264", "libav");
}

H264DecodeSupport ProbeH264DecodeSupport(
    const webrtc::VideoDecoderFactory& builtin) {
  if (!HasH264Software() &&
      !DesktopH264Format().IsCodecInList(builtin.GetSupportedFormats())) {
    return H264DecodeSupport::kUnavailable;
  }
  if (!HasGStreamerElement("vah264dec", "va") ||
      !HasGStreamerElement("h264parse", "videoparsersbad")) {
    return H264DecodeSupport::kSoftware;
  }
  // The plugin registry can outlive access to the render node. READY opens
  // the VA device without starting streaming or waiting for a keyframe.
  g_autoptr(GError) error = nullptr;
  GstElement* decoder = gst_parse_launch("vah264dec", &error);
  if (!decoder) {
    return H264DecodeSupport::kSoftware;
  }
  bool ready = !error && gst_element_set_state(decoder, GST_STATE_READY) ==
                             GST_STATE_CHANGE_SUCCESS;
  gst_element_set_state(decoder, GST_STATE_NULL);
  g_object_unref(decoder);
  return ready ? H264DecodeSupport::kHardware : H264DecodeSupport::kSoftware;
}

// Map the negotiated system-memory surface using its actual plane strides. The
// VA plugin performs the surface download; the existing GTK renderer takes
// I420.
webrtc::scoped_refptr<I420Buffer> ReadPicture(GstSample* sample) {
  GstBuffer* buffer = gst_sample_get_buffer(sample);
  GstCaps* caps = gst_sample_get_caps(sample);
  GstVideoInfo info{};
  if (!buffer || !caps ||
      GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_CORRUPTED) ||
      !gst_video_info_from_caps(&info, caps)) {
    return nullptr;
  }
  const int w = GST_VIDEO_INFO_WIDTH(&info);
  const int h = GST_VIDEO_INFO_HEIGHT(&info);
  if (w <= 0 || h <= 0 || static_cast<int64_t>(w) * h > 8192 * 4320) {
    return nullptr;
  }
  GstVideoFrame mapped{};
  if (!gst_video_frame_map(&mapped, &info, buffer, GST_MAP_READ)) {
    return nullptr;
  }
  auto plane = [&](int n) {
    return static_cast<const uint8_t*>(base::span(mapped.data)[n]);
  };
  auto stride = [&](int n) { return base::span(mapped.info.stride)[n]; };
  webrtc::scoped_refptr<I420Buffer> result;
  if (GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_NV12) {
    result = I420Buffer::Create(w, h);
    if (libyuv::NV12ToI420(plane(0), stride(0), plane(1), stride(1),
                           result->MutableDataY(), result->StrideY(),
                           result->MutableDataU(), result->StrideU(),
                           result->MutableDataV(), result->StrideV(), w, h)) {
      result = nullptr;
    }
  } else if (GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_I420) {
    result = I420Buffer::Copy(w, h, plane(0), stride(0), plane(1), stride(1),
                              plane(2), stride(2));
  }
  gst_video_frame_unmap(&mapped);
  return result;
}

class GstDecoder final : public VideoDecoder {
 public:
  GstDecoder(bool av1, bool hardware, std::optional<unsigned> stop_after)
      : av1_(av1), hardware_(hardware), stop_after_(stop_after) {}
  ~GstDecoder() override { Release(); }

  bool Configure(const Settings&) override {
    Close();
    name_ = hardware_ ? (av1_ ? "vaav1dec" : "vah264dec") : "avdec_h264";
    if (hardware_ &&
        (stop_after_ == 0 || !HasGStreamerElement(name_.c_str(), "va"))) {
      Fail("unavailable");
      return false;
    }
    // Set fixed compressed caps on appsrc. The parser extracts dimensions
    // from the sequence headers before negotiating the VA device's caps.
    const char* input =
        av1_ ? "video/x-av1,stream-format=obu-stream,alignment=tu"
             : "video/x-h264,stream-format=byte-stream,alignment=au";
    std::string config =
        std::string("appsrc name=input is-live=true format=time caps=\"") +
        input + "\"";
    if (hardware_) {
      config += av1_ ? " ! av1parse" : " ! h264parse";
    }
    config += " ! " + name_ + " name=decoder";
    if (!hardware_) {
      config += " max-threads=1";
    }
    config += hardware_ ? " ! video/x-raw,format=(string){NV12,I420}"
                        : " ! video/x-raw,format=I420";
    config += " ! appsink name=output sync=false async=false max-buffers=1";
    g_autoptr(GError) error = nullptr;
    pipeline_ = gst_parse_launch(config.c_str(), &error);
    if (pipeline_ && !error) {
      auto* bin = reinterpret_cast<GstBin*>(pipeline_);
      input_ = reinterpret_cast<GstAppSrc*>(gst_bin_get_by_name(bin, "input"));
      output_ =
          reinterpret_cast<GstAppSink*>(gst_bin_get_by_name(bin, "output"));
      if (input_ && output_ &&
          gst_element_set_state(pipeline_, GST_STATE_PLAYING) !=
              GST_STATE_CHANGE_FAILURE) {
        return true;
      }
    }
    Fail("open-error");
    return false;
  }
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* cb) override {
    callback_ = cb;
    return WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t Decode(const webrtc::EncodedImage& image, int64_t) override {
    if (!callback_ || !image.data() || !image.size()) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    const bool key = image.FrameType() == VideoFrameType::kVideoFrameKey;
    if (!frames_ && !key) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (!pipeline_ && !Configure({})) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (hardware_ && stop_after_ == frames_) {
      gst_element_set_state(pipeline_, GST_STATE_NULL);
    }
    // appsrc may retain compressed bytes past Decode(). Give the read-only
    // GstMemory its own reference to the WebRTC payload.
    auto bytes = image.GetEncodedData();
    size_t payload_size = image.size();
    if (hardware_ && !av1_ && key) {
      if (auto adjusted = PrepareVaH264Keyframe(image)) {
        bytes = std::move(adjusted);
        payload_size = bytes->size();
      }
    }
    auto* input = gst_buffer_new_wrapped_full(
        GST_MEMORY_FLAG_READONLY, const_cast<uint8_t*>(bytes->data()),
        payload_size, 0, payload_size, bytes.get(), [](gpointer ref) {
          static_cast<webrtc::EncodedImageBufferInterface*>(ref)->Release();
        });
    if (!input) {
      return Fail("buffer-error");
    }
    bytes.release();
    // Derive a monotonic PTS from the 90 kHz RTP clock, including wraparound.
    const uint32_t delta = image.RtpTimestamp() - last_rtp_;
    if (frames_) {
      ticks_ += delta;
    }
    last_rtp_ = image.RtpTimestamp();
    const GstClockTime pts =
        (ticks_ / 90000) * GST_SECOND + (ticks_ % 90000) * GST_SECOND / 90000;
    GST_BUFFER_PTS(input) = pts;
    if (!key) {
      GST_BUFFER_FLAG_SET(input, GST_BUFFER_FLAG_DELTA_UNIT);
    }
    if (gst_app_src_push_buffer(input_, input) != GST_FLOW_OK) {
      return Fail("push-error");
    }
    const auto now = base::TimeTicks::Now();
    std::optional<webrtc::ColorSpace> color;
    if (image.ColorSpace()) {
      color = *image.ColorSpace();
    }
    pending_.push_back(
        {pts, image.RtpTimestamp(), image.rotation(), color, now});

    // A VA H.264 decoder can keep a decoded reference picture in its DPB
    // until the next access unit. Let WebRTC supply that input and correlate
    // every output with the original RTP metadata, even if several are ready.
    const bool can_buffer = hardware_ && !av1_ && frames_ > 0;
    auto* sample = gst_app_sink_try_pull_sample(
        output_, (can_buffer ? 32 : 750) * GST_MSECOND);
    const bool stalled = !sample;
    if (stalled &&
        (!can_buffer || PipelineFailed() ||
         now - pending_.front().submitted >= base::Milliseconds(750))) {
      return Fail("no-output");
    }
    while (sample) {
      const bool delivered = Deliver(sample);
      gst_mini_object_unref(GST_MINI_OBJECT_CAST(sample));
      if (!delivered) {
        return Fail("invalid-output");
      }
      sample = gst_app_sink_try_pull_sample(output_, 0);
    }
    if (pending_.size() >= 16) {
      return Fail("output-backlog");
    }
    // Sparse desktop updates may have no following input to release a held
    // picture. Request a refresh for a stalled or sparse stream, rate-limited.
    constexpr uint32_t kSparseUpdateTicks = 90000 / 4;
    if (!pending_.empty() && (stalled || delta >= kSparseUpdateTicks) &&
        (last_refresh_.is_null() || now - last_refresh_ >= base::Seconds(1))) {
      last_refresh_ = now;
      return WEBRTC_VIDEO_CODEC_OK_REQUEST_KEYFRAME;
    }
    return WEBRTC_VIDEO_CODEC_OK;
  }
  DecoderInfo GetDecoderInfo() const override {
    return {hardware_ ? "VA-API" : "GStreamer-software", hardware_};
  }
  int32_t Release() override {
    Close();
    callback_ = nullptr;
    return WEBRTC_VIDEO_CODEC_OK;
  }

 private:
  struct PendingPicture {
    GstClockTime pts;
    uint32_t rtp;
    webrtc::VideoRotation rotation;
    std::optional<webrtc::ColorSpace> color;
    base::TimeTicks submitted;
  };

  bool Deliver(GstSample* sample) {
    GstBuffer* buffer = gst_sample_get_buffer(sample);
    if (!buffer) {
      return false;
    }
    auto it = std::ranges::find(pending_, GST_BUFFER_PTS(buffer),
                                &PendingPicture::pts);
    if (it == pending_.end()) {
      return false;
    }
    auto decoded = ReadPicture(sample);
    if (!decoded) {
      return false;
    }
    auto frame = webrtc::VideoFrame::Builder()
                     .set_video_frame_buffer(std::move(decoded))
                     .set_rtp_timestamp(it->rtp)
                     .set_rotation(it->rotation)
                     .set_color_space(it->color)
                     .build();
    pending_.erase(it);
    if (frames_++ == 0) {
      std::string detail;
      if (hardware_) {
        auto* element = gst_bin_get_by_name(
            reinterpret_cast<GstBin*>(pipeline_), "decoder");
        if (element && g_object_class_find_property(G_OBJECT_GET_CLASS(element),
                                                    "device-path")) {
          g_autofree gchar* path = nullptr;
          g_object_get(element, "device-path", &path, nullptr);
          if (path) {
            detail = std::string(" device=") + path;
          }
        }
        g_clear_object(&element);
      }
      Status(std::string("VIDEO_DECODER codec=") + Codec() +
             " backend=" + (hardware_ ? "VA-API" : "software") +
             " element=" + name_ + detail);
    }
    callback_->Decoded(frame);
    return true;
  }

  bool PipelineFailed() const {
    auto* bus = gst_element_get_bus(pipeline_);
    auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    g_object_unref(bus);
    if (!error) {
      return false;
    }
    gst_mini_object_unref(GST_MINI_OBJECT_CAST(error));
    return true;
  }

  int32_t Fail(const char* reason) {
    Close();
    if (hardware_) {
      Status(std::string("VIDEO_DECODER_FALLBACK codec=") + Codec() +
             " reason=" + reason);
      return WEBRTC_VIDEO_CODEC_FALLBACK_SOFTWARE;
    }
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  void Close() {
    if (pipeline_) {
      gst_element_set_state(pipeline_, GST_STATE_NULL);
    }
    g_clear_object(&input_);
    g_clear_object(&output_);
    g_clear_object(&pipeline_);
    frames_ = 0;
    ticks_ = 0;
    pending_.clear();
    last_refresh_ = {};
  }
  const char* Codec() const { return av1_ ? "AV1" : "H264"; }
  const bool av1_;
  const bool hardware_;
  const std::optional<unsigned> stop_after_;
  std::string name_;
  GstElement* pipeline_ = nullptr;
  GstAppSrc* input_ = nullptr;
  GstAppSink* output_ = nullptr;
  raw_ptr<webrtc::DecodedImageCallback> callback_ = nullptr;
  std::deque<PendingPicture> pending_;
  base::TimeTicks last_refresh_;
  unsigned frames_ = 0;
  uint32_t last_rtp_ = 0;
  uint64_t ticks_ = 0;
};

// A fresh dav1d instance needs a keyframe even when the VA failure was on a
// delta frame. Report the first software picture only after actual output.
class SoftwareAv1 final : public VideoDecoder,
                          private webrtc::DecodedImageCallback {
 public:
  explicit SoftwareAv1(std::unique_ptr<VideoDecoder> decoder)
      : decoder_(std::move(decoder)) {}
  bool Configure(const Settings& settings) override {
    first_ = true;
    return decoder_->Configure(settings) &&
           decoder_->RegisterDecodeCompleteCallback(this) ==
               WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* cb) override {
    callback_ = cb;
    return WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t Decode(const webrtc::EncodedImage& image, int64_t time) override {
    if (!callback_ ||
        (first_ && image.FrameType() != VideoFrameType::kVideoFrameKey)) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    return decoder_->Decode(image, time);
  }
  DecoderInfo GetDecoderInfo() const override {
    return decoder_->GetDecoderInfo();
  }
  int32_t Release() override {
    callback_ = nullptr;
    return decoder_->Release();
  }

 private:
  int32_t Decoded(webrtc::VideoFrame& frame) override {
    if (first_) {
      Status("VIDEO_DECODER codec=AV1 backend=dav1d");
      first_ = false;
    }
    return callback_->Decoded(frame);
  }
  const std::unique_ptr<VideoDecoder> decoder_;
  raw_ptr<webrtc::DecodedImageCallback> callback_ = nullptr;
  bool first_ = true;
};

class Factory final : public webrtc::VideoDecoderFactory {
 public:
  Factory(std::unique_ptr<webrtc::VideoDecoderFactory> builtin,
          std::optional<unsigned> stop_after)
      : builtin_(std::move(builtin)),
        stop_after_(stop_after),
        h264_support_(ProbeH264DecodeSupport(*builtin_)),
        h264_only_(base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
                       "viewer-video-codec") == "h264") {
    if (h264_only_) {
      Status(GetSupportedFormats().empty() ? "VIDEO_DECODER_FORMATS NONE"
                                           : "VIDEO_DECODER_FORMATS H264_ONLY");
    }
  }
  std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override {
    return DesktopDecoderFormats(builtin_->GetSupportedFormats(), h264_support_,
                                 h264_only_);
  }
  std::unique_ptr<VideoDecoder> Create(
      const webrtc::Environment& env,
      const webrtc::SdpVideoFormat& format) override {
    if (h264_only_ && !format.IsSameCodec(DesktopH264Format())) {
      return nullptr;
    }
    const bool av1 = format.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0());
    std::unique_ptr<VideoDecoder> sw;
    if (format.IsSameCodec(DesktopH264Format()) && HasH264Software()) {
      sw = std::make_unique<GstDecoder>(false, false, std::nullopt);
    } else {
      sw = builtin_->Create(env, format);
      if (!sw) {
        return nullptr;
      }
      if (av1) {
        sw = std::make_unique<SoftwareAv1>(std::move(sw));
      } else if (!format.IsSameCodec(DesktopH264Format())) {
        return TrackVp9Decoder(format, std::move(sw));
      }
    }
    return webrtc::CreateVideoDecoderSoftwareFallbackWrapper(
        env, std::move(sw),
        std::make_unique<GstDecoder>(av1, true, stop_after_));
  }

 private:
  const std::unique_ptr<webrtc::VideoDecoderFactory> builtin_;
  const std::optional<unsigned> stop_after_;
  const H264DecodeSupport h264_support_;
  const bool h264_only_;
};
}  // namespace
std::unique_ptr<webrtc::VideoDecoderFactory> WithLinuxVideoDecoders(
    std::unique_ptr<webrtc::VideoDecoderFactory> builtin,
    std::optional<unsigned> stop_after_frames_for_testing) {
  return std::make_unique<Factory>(std::move(builtin),
                                   stop_after_frames_for_testing);
}
}  // namespace remote_desktop
