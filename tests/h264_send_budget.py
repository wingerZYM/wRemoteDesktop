#!/usr/bin/env python3
"""Audit one static H.264 delta using Host samples available at decision time."""

import argparse
import json
from collections import deque
from pathlib import Path

from replay_video import records, replay


# Experimental limits for one-second Host reports. Encoded bytes and RTP
# payload differ slightly even after all data has been sent.
QUEUE_NOISE_BYTES = 2048
MAX_AGE_MS = 1250


def observations(samples):
    """Bound counter drift to three intervals. Never carry evidence across a reset."""
    changes = deque(maxlen=3)
    previous = None
    prior_rate = None
    prior_end = 0
    for row in replay(samples):
        time = row["elapsed_ms"]
        identity = tuple(row.get(k) for k in (
            "adaptive_epoch", "encoder_codec", "encoder_backend", "width", "height"))
        valid = (row["state"] != "baseline" and row["streams"] == 1
                 and row.get("encoder_codec") == "H264" and identity == previous
                 and 500 <= row["sample_ms"] <= 1500)
        previous = identity
        if not valid:
            changes.clear()
            prior_rate = None
            prior_end = 0
            yield dict(sample_end_ms=time, state="unavailable")
            continue

        # The newest interval can start with old data still draining. Count
        # only positive carry, never unused capacity from an earlier interval.
        changes.append((row["encoded_bytes"] - row["primary_bytes"],
                        row["key_frames"], row["encoded_frames"]))
        end = if_flushed = 0
        for change, keys, frames in changes:
            start = end
            end = max(0, start + change)
            # A new IDR may remove queued deltas, but not a queued key.
            # A sample with multiple frames does not tell us their order.
            if keys:
                if_flushed = max(0, change) if frames == 1 else 0
            else:
                if_flushed = max(0, if_flushed + change)
        # Rolling a burst out of the window can look like delivery. Show
        # the effect separately, without carrying unbounded counter drift.
        expired = max(0, prior_end + changes[-1][0] - end)
        prior_end = end
        # A newly encoded frame can arrive at the very end of the interval.
        # Its partial send rate alone cannot establish a capacity limit.
        if row["state"] == "idle" and end > QUEUE_NOISE_BYTES:
            # No new output and no RTP despite inferred debt. An old frame
            # may have been discarded, or the path may be stalled.
            state = "uncertain"
            changes.clear()
            prior_end = 0
        elif start > QUEUE_NOISE_BYTES and end > QUEUE_NOISE_BYTES:
            state = "backlogged"
        elif end > QUEUE_NOISE_BYTES:
            state = "building"
        elif row["state"] == "idle":
            state = "idle"
        else:
            state = "active"
        rate = row["primary_bytes"] * 8000 // row["sample_ms"]
        # Compare two completed, busy intervals only. Never infer recovery
        # from a quiet report, a possible key flush, or an RTX burst.
        loss_signal = bool(row["retry_bytes"] or row["nack_delta"] or row["pli_delta"])
        clean = (state == "backlogged" and rate > 0 and if_flushed == end
                 and expired <= QUEUE_NOISE_BYTES and not row["key_frames"]
                 and not loss_signal)
        recovering = (clean and prior_rate is not None
                      and rate * 100 >= prior_rate * 115
                      and start - end > QUEUE_NOISE_BYTES)
        prior_rate = rate if clean else None
        yield dict(sample_end_ms=time, state=state, sample_ms=row["sample_ms"],
                   primary_bytes=row["primary_bytes"], retry_bytes=row["retry_bytes"],
                   primary_bps=rate, mean_delay_us=row.get("rtp_mean_delay_us"),
                   queue_if_flushed_bytes=if_flushed, window_expired_bytes=expired,
                   recovering=recovering, clean_backlog=clean, loss_signal=loss_signal,
                   new_output=bool(row["encoded_bytes"] or row["encoded_frames"]),
                   queue_start_bytes=start, queue_end_bytes=end)


def budget(observation, at_ms, deadline_ms, allocation_kbps, *,
           reserve_ms=150, pending_bytes=0, release_on_drain=False):
    """Conservative payload estimate, without credit for unobserved draining."""
    if (not 0 <= at_ms < deadline_ms or allocation_kbps <= 0
            or reserve_ms < 0 or pending_bytes < 0):
        raise ValueError("require 0 <= at < deadline, positive allocation and nonnegative costs")
    room_ms = max(0, deadline_ms - at_ms - reserve_ms)
    limit = allocation_kbps * 1000
    result = dict(at_ms=at_ms, deadline_ms=deadline_ms, reserve_ms=reserve_ms,
                  allocation_kbps=allocation_kbps, pending_bytes=pending_bytes,
                  allocation_bytes=room_ms * limit // 8000,
                  sample=observation, budget_bytes=None, rate_bps=None)
    if not observation:
        return dict(result, reason="unavailable")
    age = at_ms - observation["sample_end_ms"]
    if age < 0:
        raise ValueError("sample ends after the proposed input")
    if age > MAX_AGE_MS:
        return dict(result, reason="stale")
    if observation["state"] in ("unavailable", "uncertain"):
        return dict(result, reason=observation["state"])
    release = (release_on_drain and observation["recovering"]
               and observation["primary_bps"] < limit)
    constrained = observation["state"] == "backlogged" and not release
    rate = min(limit, observation["primary_bps"]) if constrained else limit
    queued = observation["queue_end_bytes"] + pending_bytes
    return dict(result, rate_bps=rate, budget_bytes=max(0, room_ms * rate // 8000 - queued),
                reason="primary" if rate < limit else "draining" if release else "allocation")


def recheck(initial, updates, retry_ms):
    """Retry an unsent delta without treating lost window history as delivery."""
    at_ms, deadline = initial["at_ms"], initial["deadline_ms"]
    if not at_ms + 550 <= retry_ms < deadline:
        raise ValueError("retry must be at least 550 ms later and before the deadline")
    result = dict(at_ms=retry_ms, budget_bytes=None)
    first = initial["sample"]
    if initial["rate_bps"] is None:
        return dict(result, reason=initial["reason"])
    if first["state"] != "backlogged":
        return dict(result, reason="no-backlog")
    if (not first["clean_backlog"] or initial["pending_bytes"]
            or initial["reason"] == "draining"):
        return dict(result, reason="uncertain")
    rate = initial["rate_bps"]
    queued = first["queue_end_bytes"]
    previous = first["sample_end_ms"]
    for item in updates:
        end = item["sample_end_ms"]
        if end > retry_ms:
            break
        if (end <= at_ms or item["state"] in ("unavailable", "uncertain")
                or end - previous != item["sample_ms"]):
            return dict(result, reason="discontinuity")
        if item["new_output"] or item["loss_signal"]:
            return dict(result, reason="changed")
        if not item["primary_bytes"] and queued > QUEUE_NOISE_BYTES:
            return dict(result, reason="no-progress")
        previous = end
        # A three-interval window may have aged out the original burst.
        # Keep its balance and count only observed primary payload once.
        queued = max(0, queued - item["primary_bytes"])
        if queued > QUEUE_NOISE_BYTES:
            rate = min(rate, item["primary_bps"])
    if previous <= at_ms or retry_ms - previous > MAX_AGE_MS:
        return dict(result, reason="no-fresh-report")
    room = max(0, deadline - retry_ms - initial["reserve_ms"])
    return dict(result, reason="rechecked", rate_bps=rate, sample_end_ms=previous,
                queue_end_bytes=queued, budget_bytes=max(0, room * rate // 8000 - queued))


def headroom(rate_bps, room_ms, queued_bytes, candidate_bytes, drop_percent):
    """Stress one payload budget. Never turn spare time into a higher rate."""
    if (rate_bps < 0 or room_ms < 0 or queued_bytes < 0 or candidate_bytes <= 0
            or not 0 <= drop_percent <= 100):
        raise ValueError("invalid payload estimate, time, rate or percentage")
    needed = (queued_bytes + candidate_bytes) * 8000
    capacity = room_ms * rate_bps
    # Round required throughput up and tolerable loss down. A negative
    # margin means even the original estimate would miss the deadline.
    minimum = (needed + room_ms - 1) // room_ms if room_ms else None
    margin = (capacity - needed) * 1000 // capacity if capacity else None
    available = capacity * (100 - drop_percent) // (100 * 8000)
    return dict(room_ms=room_ms, queued_bytes=queued_bytes, candidate_bytes=candidate_bytes,
                minimum_bps=minimum, margin_permille=margin, drop_percent=drop_percent,
                budget_after_drop=max(0, available - queued_bytes),
                fits_after_drop=available >= queued_bytes + candidate_bytes)


def audit(samples, at_ms, deadline_ms, allocation_kbps, *, retry_ms=None,
          candidate_bytes=None, drop_percent=0, **kwargs):
    if not 0 <= drop_percent <= 100:
        raise ValueError("drop must be between 0 and 100 percent")
    if drop_percent and candidate_bytes is None:
        raise ValueError("a drop requires the predicted candidate size")
    if candidate_bytes is not None and candidate_bytes <= 0:
        raise ValueError("candidate size must be positive")
    latest = None
    updates = []
    for item in observations(samples):
        if item["sample_end_ms"] <= at_ms:
            latest = item
        elif retry_ms is None or item["sample_end_ms"] > retry_ms:
            break
        else:
            updates.append(item)
    result = budget(latest, at_ms, deadline_ms, allocation_kbps, **kwargs)
    if retry_ms is not None:
        if kwargs.get("release_on_drain"):
            raise ValueError("retry requires the original rate clamp")
        result["retry"] = recheck(result, updates, retry_ms)
    if candidate_bytes is not None:
        # A retry can have a different QP. The supplied prediction belongs
        # only to the final input. Never reuse an invalidated initial sample.
        decision = result.get("retry", result)
        decision["headroom"] = None
        if decision["budget_bytes"] is not None:
            queued = (decision["queue_end_bytes"] if retry_ms is not None else
                      latest["queue_end_bytes"] + result["pending_bytes"])
            room = max(0, deadline_ms - decision["at_ms"] - result["reserve_ms"])
            decision["headroom"] = headroom(decision["rate_bps"], room, queued,
                                            candidate_bytes, drop_percent)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="Host log, video_samples.jsonl or diagnostics ZIP")
    parser.add_argument("--at-ms", required=True, type=int, help="input on the Host elapsed_ms clock")
    parser.add_argument("--deadline-ms", required=True, type=int, help="deadline on the same clock")
    parser.add_argument("--allocation-kbps", required=True, type=int,
                        help="current video allocation, independent of the last Host sample")
    parser.add_argument("--reserve-ms", type=int, default=150)
    parser.add_argument("--retry-ms", type=int,
                        help="recheck an unsent candidate at a later Host input time")
    parser.add_argument("--release-on-drain", action="store_true",
                        help="compare releasing the rate clamp as a busy queue drains")
    parser.add_argument("--pending-bytes", type=int, default=0,
                        help="additional payload since the last report, excluding the candidate")
    parser.add_argument("--candidate-bytes", type=int,
                        help="predicted payload at the final input (retry if requested)")
    parser.add_argument("--drop-percent", type=int, default=0,
                        help="model an immediate rate loss for the remaining send time")
    args = parser.parse_args()
    try:
        result = audit(records(args.log), args.at_ms, args.deadline_ms, args.allocation_kbps,
                       reserve_ms=args.reserve_ms, pending_bytes=args.pending_bytes,
                       release_on_drain=args.release_on_drain, retry_ms=args.retry_ms,
                       candidate_bytes=args.candidate_bytes, drop_percent=args.drop_percent)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps(result))


if __name__ == "__main__":
    main()
