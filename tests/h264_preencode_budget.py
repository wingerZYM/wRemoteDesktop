#!/usr/bin/env python3
"""Replay the first optional delta after one isolated replacement QP 51 IDR.

Input is one JSON object per trial. Counters are cumulative. Anchor the
series at the last report before the IDR, with no older video outstanding.
Use one epoch per route, encoder and stream set. Primary excludes RTX and
padding. Audio includes RTP headers. See docs/testing.md for the schema.
"""

import argparse
import json
from pathlib import Path

from h264_send_budget import MAX_AGE_MS, QUEUE_NOISE_BYTES

COUNTERS = ("encoded_bytes", "frames", "keys", "primary_bytes",
            "retry_bytes", "audio_bytes")


def _history_price(key_bytes, reference, previous):
    """Use only the immediately preceding accepted first delta."""
    if not reference or not previous:
        return None
    for name in ("encoder", "width", "height"):
        if reference.get(name) is None or reference[name] != previous.get(name):
            return None
    if (reference["width"] <= 0 or reference["height"] <= 0
            or reference.get("key_bytes", key_bytes) != key_bytes
            or reference.get("wave") is None or previous.get("wave") is None
            or reference["wave"] != previous["wave"] + 1
            or previous.get("first_qp") != 46 or (previous.get("first_bytes") or 0) <= 0):
        return None
    for frame in (reference, previous):
        if frame.get("key_qp") != 51 or frame.get("replacement") is not True:
            return None
    # Same layout tests as the consecutive-stop experiment. A one-pixel
    # shift can change the cost of the first delta.
    for field, percent in (("key_bytes", 2), ("busy", 3), ("x4", 10), ("y8", 10)):
        old = previous.get(field)
        new = key_bytes if field == "key_bytes" else reference.get(field)
        if old is None or old <= 0 or new is None or abs(new - old) * 100 > old * percent:
            return None
    # Exploratory allowance of three percentage points of the current IDR.
    denominator = 100 * previous["key_bytes"]
    numerator = key_bytes * (100 * previous["first_bytes"] + 3 * previous["key_bytes"])
    return (numerator + denominator - 1) // denominator


def _full_cost(key_bytes, predicted):
    return predicted if predicted is not None else (key_bytes * 125 + 99) // 100


def _choose(key_bytes, rate_kbps, queued, at_ms, still_qp, predicted=None):
    # Only the three measured alternatives to a QP 46 candidate.
    def room(duration):
        return max(0, min(9500 - at_ms, duration) * rate_kbps // 8 - queued)

    full, partial = room(3000), room(1200)
    cost = _full_cost(key_bytes, predicted)
    qp = next((level for level, fits in (
        (46, cost <= full), (47, key_bytes * 55 <= partial * 100),
        (48, key_bytes * 35 <= partial * 100)) if still_qp <= level and fits), None)
    return dict(qp=qp, full_bytes=full, partial_bytes=partial)


def _can_defer(at_ms, limit, queued, cost):
    # One normal retry plus 50 ms of input jitter. Do not assume any
    # further draining. Leave room for one more packet at the deadline.
    later = at_ms + 550 + 50
    return (not queued and later <= 8000
            and min(3000, 9500 - later) * limit // 8 >= cost + 1200)


def evaluate(*, at_ms, allocation_kbps, key_bytes, reports, still_qp=46,
             progress=None, reference=None, previous=None, consider_wait=False):
    """Test-only comparison. The caller supplies the original video ceiling."""
    if not (0 <= at_ms <= 8000 and allocation_kbps > 0 and key_bytes > 0
            and 0 < still_qp <= 51):
        raise ValueError("invalid input time, allocation, reference size or QP")
    # A request in flight at the input is not an observation.
    samples = [r for r in reports if r["seen_ms"] <= at_ms]
    if len(samples) < 3 or any(
            r.get(k) is None for r in samples
            for k in (*COUNTERS, "request_ms", "stamp_us", "epoch")):
        return dict(state="missing")
    first, last = samples[0], samples[-1]
    if at_ms - last["request_ms"] > MAX_AGE_MS:
        return dict(state="stale")
    for r in samples:
        if (r["epoch"] != first["epoch"] or r["request_ms"] > r["seen_ms"]
                or any(r[k] < 0 for k in COUNTERS)):
            return dict(state="reset")

    queued = 0
    busy_kbps = None
    for prev, cur in zip(samples, samples[1:]):
        dt = cur["request_ms"] - prev["request_ms"]
        if (not 250 <= dt <= 1500 or cur["stamp_us"] <= prev["stamp_us"]
                or cur["request_ms"] < prev["seen_ms"]
                or any(cur[k] < prev[k] for k in COUNTERS)):
            return dict(state="reset")
        if (cur["frames"] != first["frames"] + 1
                or cur["keys"] != first["keys"] + 1
                or cur["encoded_bytes"] != first["encoded_bytes"] + key_bytes):
            return dict(state="reference")
        sent = cur["primary_bytes"] - first["primary_bytes"]
        if sent > key_bytes + QUEUE_NOISE_BYTES:
            return dict(state="ambiguous")
        before, queued = queued, max(0, key_bytes - sent)
        # The interval containing the IDR can be mostly idle. So can the
        # interval that finishes it. Neither measures sustained throughput.
        if min(before, queued) > QUEUE_NOISE_BYTES:
            rate = (cur["primary_bytes"] - prev["primary_bytes"]) * 8 // dt
            busy_kbps = rate if busy_kbps is None else min(busy_kbps, rate)

    # Use the latest ~1 second of competing traffic, including a short
    # supplemental report. Do not charge audio or retries to primary again.
    start = samples[-2]
    for r in reversed(samples[:-2]):
        if last["request_ms"] - r["request_ms"] > 1500:
            break
        start = r
    dt = last["request_ms"] - start["request_ms"]
    audio = last["audio_bytes"] - start["audio_bytes"]
    retry = last["retry_bytes"] - start["retry_bytes"]
    shared_bps = last.get("available_bps")
    if shared_bps is None or shared_bps <= 0:
        return dict(state="missing")
    residual = max(0, (shared_bps * dt - (audio + retry) * 8000) // (1000 * dt))
    limit = min(2000, allocation_kbps, residual)
    if busy_kbps is not None:
        limit = min(limit, busy_kbps)
    extra = {}
    if progress is not None:
        # Frame-local total, not a delta since the last stats request.
        # Never infer delivery from elapsed time or lift a measured limit.
        payload = progress.get("primary_bytes")
        sampled_at = progress.get("at_ms")
        valid = (progress.get("epoch") == last["epoch"]
                 and progress.get("frame") == last["frames"]
                 and sampled_at is not None and last["seen_ms"] <= sampled_at <= at_ms
                 and payload is not None
                 and sent <= payload <= key_bytes + QUEUE_NOISE_BYTES)
        extra.update(progress_used=valid, reported_queue_bytes=queued)
        if valid:
            queued = max(0, key_bytes - payload)
    predicted = _history_price(key_bytes, reference, previous)
    if reference is not None or previous is not None:
        extra["history_used"] = predicted is not None
        extra["qp46_bytes"] = _full_cost(key_bytes, predicted)
    if consider_wait:
        # Report the current choice too. The caller cancels on motion or
        # replays one fresh input with the old ceiling and no second wait.
        extra["can_defer"] = bool(
            still_qp <= 46 and predicted is not None and extra.get("progress_used")
            and _can_defer(at_ms, limit, queued, predicted))
    return dict(state="measured", queued_bytes=queued, busy_kbps=busy_kbps,
                traffic_ms=dt, audio_bytes=audio, retry_bytes=retry,
                residual_kbps=residual, limit_kbps=limit,
                **extra, **_choose(key_bytes, limit, queued, at_ms, still_qp, predicted))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trials", type=Path)
    with parser.parse_args().trials.open() as trials:
        for line in trials:
            print(json.dumps(evaluate(**json.loads(line))))


if __name__ == "__main__":
    main()
