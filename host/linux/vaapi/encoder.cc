// Encode desktop frames on DRM render nodes through the GStreamer VA plugin.
#include "remote_desktop/host/codec/encoder.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video-event.h>
#include <gst/video/video-info.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/strings/stringprintf.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/threading/sequence_bound.h"
#include "remote_desktop/shared/linux/gstreamer/gst_stubs.h"
#include "remote_desktop/shared/linux/gstreamer/runtime.h"
#include "remote_desktop/shared/runtime.h"
#include "third_party/libyuv/include/libyuv/convert_from_argb.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

namespace remote_desktop {
namespace {
using Encoder = remoting::WebrtcVideoEncoder;

class Stream {
 public:
  ~Stream() {
    if (pipeline_) {
      gst_element_set_state(pipeline_, GST_STATE_NULL);
    }
    g_clear_object(&source_);
    g_clear_object(&sink_);
    g_clear_object(&encoder_);
    g_clear_object(&pipeline_);
  }

  bool Open(const char* factory, bool av1, webrtc::DesktopSize size, int fps) {
    if (!HasGStreamerElement(factory, "va")) {
      return false;
    }
    gst_video_info_init(&info_);
    // 4:2:0 H.264 signals visible dimensions in pairs of pixels. Keep
    // AV1's original visible dimensions, including odd sizes.
    const int w = av1 ? size.width() : (size.width() + 1) & ~1;
    const int h = av1 ? size.height() : (size.height() + 1) & ~1;
    if (!gst_video_info_set_format(&info_, GST_VIDEO_FORMAT_NV12, w, h)) {
      return false;
    }
    const char* output =
        av1 ? "av1parse ! "
              "video/x-av1,profile=main,stream-format=obu-stream,alignment=tu"
            : "video/x-h264,profile=main ! h264parse config-interval=-1 ! "
              "video/x-h264,stream-format=byte-stream,alignment=au";
    auto description = base::StringPrintf(
        "appsrc name=input is-live=true format=time ! "
        "video/x-raw,format=NV12,width=%d,height=%d,framerate=%d/1 ! "
        "%s name=encoder ! %s ! appsink name=output sync=false async=false "
        "max-buffers=1",
        w, h, fps, factory, output);
    g_autoptr(GError) error = nullptr;
    pipeline_ = gst_parse_launch(description.c_str(), &error);
    if (!pipeline_ || error) {
      return false;
    }
    auto* bin = reinterpret_cast<GstBin*>(pipeline_);
    source_ = reinterpret_cast<GstAppSrc*>(gst_bin_get_by_name(bin, "input"));
    sink_ = reinterpret_cast<GstAppSink*>(gst_bin_get_by_name(bin, "output"));
    encoder_ = gst_bin_get_by_name(bin, "encoder");
    if (!source_ || !sink_ || !encoder_ || !SetRateControl(av1)) {
      return false;
    }
    auto* hierarchy =
        UintProperty(G_OBJECT_GET_CLASS(encoder_), "hierarchical-level");
    if (av1 && hierarchy &&
        (hierarchy->parent_instance.flags & G_PARAM_WRITABLE) &&
        hierarchy->minimum <= 1 && hierarchy->maximum >= 1) {
      // A remoting stream may be idle indefinitely after submitting one frame.
      // Disable prediction from future inputs while retaining forward
      // references.
      g_object_set(encoder_, "hierarchical-level", 1u, nullptr);
    }
    name_ = factory;
    return true;
  }

  std::unique_ptr<Encoder::EncodedFrame> Encode(
      const webrtc::DesktopFrame& frame,
      const Encoder::FrameParams& params,
      webrtc::VideoCodecType codec) {
    const int bitrate = std::clamp(params.bitrate_kbps, 1, 100000);
    if (!cqp_ && bitrate != bitrate_) {
      g_object_set(encoder_, "bitrate", static_cast<guint>(bitrate), nullptr);
    }
    bitrate_ = bitrate;
    const bool first = !started_;
    if (first) {
      if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) ==
          GST_STATE_CHANGE_FAILURE) {
        return nullptr;
      }
      started_ = true;
    } else if (params.key_frame &&
               !gst_element_send_event(
                   encoder_, gst_video_event_new_upstream_force_key_unit(
                                 GST_CLOCK_TIME_NONE, TRUE, 0))) {
      return nullptr;
    }

    // GstVideoInfo includes the alignment and padding required for NV12.
    auto* pixels = static_cast<guint8*>(g_try_malloc0(info_.size));
    if (!pixels) {
      return nullptr;
    }
    // SAFETY: gst_video_info_set_format computed both plane offsets, strides
    // and the allocation size for the exact input dimensions.
    if (libyuv::ARGBToNV12(
            frame.data(), frame.stride(), pixels, info_.stride[0],
            UNSAFE_BUFFERS(pixels + info_.offset[1]), info_.stride[1],
            frame.size().width(), frame.size().height()) != 0) {
      g_free(pixels);
      return nullptr;
    }
    // Chroma already covers ceil(w/2) by ceil(h/2). Extend the last
    // luma column/row into the H.264 padding without reading past capture.
    const int width = frame.size().width(), height = frame.size().height();
    // SAFETY: GstVideoInfo allocated stride[0] bytes for each coded Y row.
    auto y =
        UNSAFE_BUFFERS(base::span(pixels, info_.size)).first(info_.offset[1]);
    const size_t stride = info_.stride[0];
    if (width < info_.width) {
      for (int row = 0; row < height; ++row) {
        const size_t edge = row * stride + width;
        y[edge] = y[edge - 1];
      }
    }
    if (height < info_.height) {
      y.subspan(height * stride, static_cast<size_t>(info_.width))
          .copy_from(y.subspan((height - 1) * stride,
                               static_cast<size_t>(info_.width)));
    }
    GstBuffer* input = gst_buffer_new_wrapped(pixels, info_.size);
    auto duration = std::max(params.duration, base::Microseconds(1));
    GST_BUFFER_PTS(input) = pts_;
    GST_BUFFER_DURATION(input) = duration.InNanoseconds();
    pts_ += GST_BUFFER_DURATION(input);
    if (gst_app_src_push_buffer(source_, input) !=
        GST_FLOW_OK) {  // push consumes input
      return nullptr;
    }
    GstSample* sample = gst_app_sink_try_pull_sample(sink_, 750 * GST_MSECOND);
    if (!sample) {
      return nullptr;
    }
    auto* output = gst_sample_get_buffer(sample);
    const size_t bytes = output ? gst_buffer_get_size(output) : 0;
    std::unique_ptr<Encoder::EncodedFrame> result;
    if (bytes && bytes <= 32u * 1024u * 1024u) {
      const bool key =
          !GST_BUFFER_FLAG_IS_SET(output, GST_BUFFER_FLAG_DELTA_UNIT);
      auto data = webrtc::EncodedImageBuffer::Create(bytes);
      if (((!first && !params.key_frame) || key) &&
          gst_buffer_extract(output, 0, data->data(), bytes) == bytes) {
        result = std::make_unique<Encoder::EncodedFrame>();
        result->data = std::move(data);
        result->codec = codec;
        result->dimensions = {info_.width, info_.height};
        result->key_frame = key;
        result->quantizer = 0;
        if (cqp_) {
          UpdateQuantizer(bytes, duration);
        }
        if (first) {
          Status("VIDEO_VAAPI encoder=" + name_ + " rate-control=" + mode_);
        }
      }
    }
    gst_mini_object_unref(GST_MINI_OBJECT_CAST(sample));
    return result;
  }

 private:
  // The GLib type-check macros index GLib's fixed fundamental type table.
  static GParamSpecUInt* UintProperty(GObjectClass* props, const char* name) {
    auto* spec = g_object_class_find_property(props, name);
    // SAFETY: G_TYPE_PARAM_UINT is a public constant index into
    // g_param_spec_types.
    return spec && UNSAFE_BUFFERS(G_IS_PARAM_SPEC_UINT(spec))
               ? UNSAFE_BUFFERS(G_PARAM_SPEC_UINT(spec))
               : nullptr;
  }

  bool SetRateControl(bool av1) {
    auto* props = G_OBJECT_GET_CLASS(encoder_);
    auto* rc = g_object_class_find_property(props, "rate-control");
    // SAFETY: G_TYPE_PARAM_ENUM is a public constant index into
    // g_param_spec_types.
    if (!rc || !UNSAFE_BUFFERS(G_IS_PARAM_SPEC_ENUM(rc))) {
      return false;
    }
    auto* values = UNSAFE_BUFFERS(G_PARAM_SPEC_ENUM(rc))->enum_class;
    for (const char* mode : {"cbr", "vbr", "cqp"}) {
      if (const auto* entry = g_enum_get_value_by_nick(values, mode)) {
        cqp_ = g_str_equal(mode, "cqp");
        if (cqp_) {
          single_qp_ = av1;
          auto* intra = UintProperty(props, av1 ? "qp" : "qpi");
          auto* inter = av1 ? intra : UintProperty(props, "qpp");
          if (!intra || !inter) {
            return false;
          }
          min_qp_ = std::max(intra->minimum, inter->minimum);
          max_qp_ = std::min(intra->maximum, inter->maximum);
          if (min_qp_ > max_qp_) {
            return false;
          }
          qp_ = std::clamp(inter->default_value, min_qp_, max_qp_);
        } else if (!g_object_class_find_property(props, "bitrate")) {
          continue;
        }
        g_object_set(encoder_, "rate-control", entry->value, nullptr);
        mode_ = mode;
        return true;
      }
    }
    return false;
  }

  void UpdateQuantizer(size_t bytes, base::TimeDelta duration) {
    // Drivers exposing only CQP still need to follow the WebRTC bitrate target.
    window_ += duration;
    actual_bits_ += bytes * 8.0;
    target_bits_ += bitrate_ * 1000.0 * duration.InSecondsF();
    if (window_ < base::Milliseconds(500)) {
      return;
    }
    const guint previous = qp_;
    if (actual_bits_ > target_bits_ * 1.15 && qp_ < max_qp_) {
      qp_ += std::min(3u, max_qp_ - qp_);
    } else if (actual_bits_ < target_bits_ * 0.80 && qp_ > min_qp_) {
      --qp_;
    }
    window_ = {};
    actual_bits_ = 0;
    target_bits_ = 0;
    if (qp_ != previous) {
      if (single_qp_) {
        g_object_set(encoder_, "qp", qp_, nullptr);
      } else {
        g_object_set(encoder_, "qpi", qp_, "qpp", qp_, nullptr);
      }
    }
  }

  GstElement* pipeline_ = nullptr;
  GstElement* encoder_ = nullptr;
  GstAppSrc* source_ = nullptr;
  GstAppSink* sink_ = nullptr;
  GstVideoInfo info_{};
  std::string name_;
  std::string mode_;
  bool cqp_ = false;
  bool single_qp_ = false;
  bool started_ = false;
  guint qp_ = 0;
  guint min_qp_ = 0;
  guint max_qp_ = 0;
  int bitrate_ = 0;
  GstClockTime pts_ = 0;
  base::TimeDelta window_;
  double actual_bits_ = 0;
  double target_bits_ = 0;
};

// All driver calls (including teardown) run off the remoting encoder sequence.
class Worker {
 public:
  explicit Worker(webrtc::VideoCodecType codec) : codec_(codec) {}
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              Encoder::FrameParams params,
              Encoder::EncodeCallback done) {
    if (!stream_ || !size_.equals(frame->size())) {
      stream_.reset();
      size_ = frame->size();
      if (size_.is_empty() || size_.width() > 8192 || size_.height() > 8192) {
        std::move(done).Run(
            Encoder::EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY, nullptr);
        return;
      }
      bool available = false;
      const bool av1 = codec_ == webrtc::kVideoCodecAV1;
      const auto factories = av1 ? std::array{"vaav1enc", "vaav1lpenc"}
                                 : std::array{"vah264enc", "vah264lpenc"};
      for (const char* factory : factories) {
        auto candidate = std::make_unique<Stream>();
        if (!candidate->Open(factory, av1, size_,
                             std::clamp(params.fps, 1, 120))) {
          continue;
        }
        available = true;
        if (auto packet = candidate->Encode(*frame, params, codec_)) {
          stream_ = std::move(candidate);
          std::move(done).Run(Encoder::EncodeResult::SUCCEEDED,
                              std::move(packet));
          return;
        }
      }
      std::move(done).Run(
          available ? Encoder::EncodeResult::UNKNOWN_ERROR
                    : Encoder::EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY,
          nullptr);
      return;
    }
    auto packet = stream_->Encode(*frame, params, codec_);
    auto status = packet ? Encoder::EncodeResult::SUCCEEDED
                         : Encoder::EncodeResult::UNKNOWN_ERROR;
    std::move(done).Run(status, std::move(packet));
  }

 private:
  const webrtc::VideoCodecType codec_;
  webrtc::DesktopSize size_;
  std::unique_ptr<Stream> stream_;
};

class VaapiEncoder final : public Encoder {
 public:
  explicit VaapiEncoder(webrtc::VideoCodecType codec)
      : worker_(base::ThreadPool::CreateSequencedTaskRunner(
                    {base::MayBlock(), base::TaskPriority::USER_VISIBLE}),
                codec) {}
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    worker_.AsyncCall(&Worker::Encode)
        .WithArgs(std::move(frame), params,
                  base::BindPostTaskToCurrentDefault(std::move(done)));
  }

 private:
  base::SequenceBound<Worker> worker_;
};
}  // namespace

std::unique_ptr<Encoder> CreateNativeHardwareEncoder(
    webrtc::VideoCodecType codec) {
  // The GStreamer va plugin used here has no VP9 encoder. VP9 hardware
  // encoding on Linux is supplied by Chromium's VA-API VEA.
  if (codec == webrtc::kVideoCodecVP9) {
    return nullptr;
  }
  return std::make_unique<VaapiEncoder>(codec);
}
}  // namespace remote_desktop
