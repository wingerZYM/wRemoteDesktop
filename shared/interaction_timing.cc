#include "remote_desktop/shared/interaction_timing.h"

#include <algorithm>
#include <limits>

namespace remote_desktop::diagnostics {
namespace {

constexpr auto kMaxLatency = base::Seconds(60);
constexpr size_t kMaxInputs = 1024;
constexpr size_t kMaxFrames = 128;

int Milliseconds(base::TimeDelta delay) {
  return std::clamp<int64_t>(delay.InMilliseconds(), 0,
                             std::numeric_limits<int>::max());
}

}  // namespace

InteractionInterval::InteractionInterval() = default;
InteractionInterval::InteractionInterval(const InteractionInterval&) = default;
InteractionInterval& InteractionInterval::operator=(
    const InteractionInterval&) = default;

InteractionTiming::InteractionTiming() = default;
InteractionTiming::~InteractionTiming() = default;

void InteractionTiming::ResetPath(base::TimeTicks now) {
  if (!waiting_.is_null()) {
    interval_.paint_wait_ms =
        std::max(interval_.paint_wait_ms, Milliseconds(now - waiting_));
  }
  pending_.clear();
  frames_.clear();
  received_ = painted_ = waiting_ = {};
}

void InteractionTiming::QueueDelay(bool keyboard, uint32_t ms) {
  if (ms > kMaxLatency.InMilliseconds()) {
    return;
  }
  auto& maximum =
      keyboard ? interval_.key_queue_max_ms : interval_.mouse_queue_max_ms;
  maximum = std::max(maximum, static_cast<int>(ms));
}

void InteractionTiming::Sent(InputKind kind, base::TimeTicks sent) {
  if (kind == InputKind::kCount || sent.is_null()) {
    return;
  }
  ++interval_.inputs.at(static_cast<size_t>(kind)).sent;
  // A coarse clock can give two inputs the same timestamp. Don't guess.
  if (!pending_.empty() && sent == pending_.back().sent) {
    pending_.back().kind = InputKind::kCount;
    return;
  }
  pending_.push_back({kind, sent});
  if (pending_.size() > kMaxInputs) {
    pending_.pop_front();
  }
}

void InteractionTiming::Received(uint64_t serial, base::TimeTicks now) {
  ++interval_.received;
  if (!received_.is_null()) {
    interval_.receive_gap_ms =
        std::max(interval_.receive_gap_ms, Milliseconds(now - received_));
  }
  received_ = now;
  if (waiting_.is_null()) {
    waiting_ = now;
  }
  frames_.push_back({serial, now, {}, {}});
  if (frames_.size() > kMaxFrames) {
    frames_.pop_front();
  }
}

void InteractionTiming::Painted(uint64_t serial, base::TimeTicks now) {
  auto frame = std::ranges::find(frames_.rbegin(), frames_.rend(), serial,
                                 &Frame::serial);
  if (frame == frames_.rend() || !frame->painted.is_null()) {
    return;
  }
  ++interval_.painted;
  if (!painted_.is_null()) {
    interval_.paint_gap_ms =
        std::max(interval_.paint_gap_ms, Milliseconds(now - painted_));
  }
  painted_ = frame->painted = now;
  interval_.render_max_ms =
      std::max(interval_.render_max_ms, Milliseconds(now - frame->received));
  // A multi-second gap on an unchanged desktop isn't evidence of a stall.
  // Only count waits with a decoded frame outstanding, once on recovery.
  if (!waiting_.is_null()) {
    interval_.paint_wait_ms =
        std::max(interval_.paint_wait_ms, Milliseconds(now - waiting_));
    if (now - waiting_ >= base::Milliseconds(200)) {
      ++interval_.paint_stalls;
    }
  }
  // Metal may finish the previous presentation with a newer frame queued.
  auto next = frame.base();
  waiting_ = next != frames_.end() ? next->received : base::TimeTicks();
  Match(*frame);
}

void InteractionTiming::Echo(base::TimeTicks sent,
                             base::TimeTicks draw_start,
                             base::TimeTicks draw_done,
                             base::TimeDelta capture_wait,
                             base::TimeTicks now) {
  if (sent.is_null() || draw_start < sent || draw_done < draw_start ||
      draw_done > now || now - sent > kMaxLatency) {
    return;
  }
  auto input = std::ranges::find(pending_, sent, &Input::sent);
  if (input == pending_.end() || input->kind == InputKind::kCount) {
    return;
  }

  // Chromium pairs Host and Viewer statistics by RTP timestamp. In our three
  // synchronous DrawFrame implementations the decoded frame is enqueued
  // between time_decoded and time_rendered. The latter is *not* a paint.
  Frame* match = nullptr;
  for (auto& frame : frames_) {
    if (frame.received < draw_start || frame.received > draw_done) {
      continue;
    }
    if (match || !frame.input.sent.is_null()) {
      return;
    }
    match = &frame;
  }
  if (!match) {
    return;
  }
  match->input = *input;
  match->capture_wait = capture_wait;
  ++interval_.inputs.at(static_cast<size_t>(input->kind)).echoed;
  pending_.erase(input);
  Match(*match);
}

void InteractionTiming::Match(Frame& frame) {
  if (frame.input.sent.is_null() || frame.painted.is_null()) {
    return;
  }
  auto delay = frame.painted - frame.input.sent;
  if (delay.is_negative() || delay > kMaxLatency) {
    return;
  }
  auto& response = interval_.inputs.at(static_cast<size_t>(frame.input.kind));
  // The peer supplies this duration. It must fit inside the measured
  // round trip and is never used to compute or adjust it.
  if (!frame.capture_wait.is_negative() && frame.capture_wait <= delay) {
    interval_.host_capture_wait_max_ms = std::max(
        interval_.host_capture_wait_max_ms, Milliseconds(frame.capture_wait));
  }
  ++response.matched;
  response.total_ms += Milliseconds(delay);
  response.max_ms = std::max(response.max_ms, Milliseconds(delay));
}

InteractionInterval InteractionTiming::Read(base::TimeTicks now) const {
  auto result = interval_;
  if (!received_.is_null()) {
    result.receive_age_ms = Milliseconds(now - received_);
  }
  if (!painted_.is_null()) {
    result.paint_age_ms = Milliseconds(now - painted_);
  }
  if (!waiting_.is_null()) {
    result.paint_wait_ms =
        std::max(result.paint_wait_ms, Milliseconds(now - waiting_));
  }
  return result;
}

void InteractionTiming::Rotate(base::TimeTicks now) {
  while (!pending_.empty() && now - pending_.front().sent > kMaxLatency) {
    pending_.pop_front();
  }
  while (!frames_.empty() && now - frames_.front().received > kMaxLatency) {
    frames_.pop_front();
  }
  interval_ = {};
}

}  // namespace remote_desktop::diagnostics
