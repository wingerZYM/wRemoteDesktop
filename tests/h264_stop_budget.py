#!/usr/bin/env python3
"""Estimate payload serialization for the headless Mac H.264 stop probe."""
import argparse
import json
import re
from pathlib import Path


def cadence(ticks, outputs):
    """Distinguish early inputs from scheduled attempts with no packet."""
    slots = (3200, 3750, 4300, 4850, 6000, 6550, 7100, 7650)
    retry = ticks[0]["next_frame"]
    accepted = []
    seen = []
    last = count = recovered = 0
    due = 500
    for tick in ticks:
        ms, at = tick["ms"], tick["at_ms"]
        if not seen or seen[-1] != ms:
            seen.append(ms)
            count = 0
        count += 1
        if (retry != tick["next_frame"] or at < max(last, ms)
                or count > (3 if retry else 1) or ms in accepted):
            raise ValueError("inconsistent STOP_TICK")
        tick["early_ms"] = max(0, due - at)
        if tick["scheduled"]:
            if at > 8000 or tick["early_ms"]:
                raise ValueError("invalid scheduled time")
            accepted.append(ms)
            due = at + 550
            recovered += count > 1
        last = at
    if tuple(seen) != slots or accepted != sorted(outputs):
        raise ValueError("incomplete STOP_TICK schedule or packet accounting")
    return dict(next_frame=retry, attempts=len(ticks), scheduled=len(accepted),
                rejected=len(ticks) - len(accepted), recovered=recovered,
                missed=len(slots) - len(accepted), ticks=ticks)


def scenarios(lines, *, require_origin=False):
    """Accept complete, timestamped probe runs only. Decode order follows input."""
    active = None
    expected_page = None
    frames = []
    for raw in lines:
        line = raw.strip()
        if line.startswith("STOP_BEGIN"):
            match = re.fullmatch(
                r"STOP_BEGIN late=([01]) quarters=([124]) tail=([01])"
                r"(?: kbps=([1-9]\d*))?(?: repeat_ms=([1-9]\d*))?(?: page=([1-6]))?", line)
            if active or not match:
                raise ValueError("invalid or nested STOP_BEGIN")
            active = tuple(map(int, match.groups("354")[:4]))
            page = int(match[6]) if match[6] else None
            if page != expected_page and not (expected_page is None and page == 1):
                raise ValueError("missing or out-of-order stop page")
            if page is not None:
                if active[0] != (page >= 5) or active[1] != 4 or active[2]:
                    raise ValueError("invalid stop page scenario")
                expected_page = page + 1 if page < 6 else None
            repeat_ms = int(match[5] or 5000)
            if match[5] and (not active[0] or repeat_ms > 8000):
                raise ValueError("invalid repeat_ms")
            expected_keys = [0, repeat_ms] if active[0] else [0]
            origin = skipped = limited = None
            saw_input = False
            frames = []
            ticks = []
            drops = []
        elif line.startswith("STOP_TICK"):
            match = re.fullmatch(
                r"STOP_TICK ms=(\d+) at_ms=(\d+) next_frame=([01]) scheduled=([01])", line)
            if not active or page is None or not match or skipped is not None:
                raise ValueError("invalid or misplaced STOP_TICK")
            ms, at, retry, scheduled = map(int, match.groups())
            ticks.append(dict(ms=ms, at_ms=at, next_frame=bool(retry), scheduled=bool(scheduled)))
            saw_input = True
        elif line.startswith("STOP_ORIGIN"):
            match = re.fullmatch(r"STOP_ORIGIN arm_ms=(\d+) input_ms=(\d+)", line)
            if not active or not match or origin or saw_input or skipped is not None:
                raise ValueError("invalid or misplaced STOP_ORIGIN")
            arm, input_ms = map(int, match.groups())
            # Only the Host request expires in 2 s. STOPACK can precede it.
            if not 0 <= input_ms - arm < 2000:
                raise ValueError("invalid stop key lifetime")
            origin = dict(arm_ms=arm, input_ms=input_ms, dispatch_ms=input_ms - arm)
        elif line.startswith("STOP "):
            saw_input = True
            if " skipped " in line:
                if active and page is not None:
                    match = re.fullmatch(r"STOP late=([01]) ms=(-?\d+) skipped tail=0", line)
                    if not match or int(match[1]) != active[0]:
                        raise ValueError("invalid skipped series input")
                    if int(match[2]) > 0:
                        drops.append(int(match[2]))
                continue
            match = re.fullmatch(
                r"STOP late=([01]) ms=(\d+) key=([01]) qp=(\d+) bytes=(\d+) "
                r"text=(-?\d+\.\d+) tail=([01]) ready_us=(\d+)", line)
            if not active or not match:
                raise ValueError("expected timestamped STOP output from mac_host_codec_test")
            late, ms, key, qp, size, score, tail, ready = match.groups()
            frame = dict(ms=int(ms), key=bool(int(key)), qp=int(qp), bytes=int(size),
                         text=float(score), tail=bool(int(tail)), ready_us=int(ready))
            if (int(late) != active[0] or int(tail) > active[2]
                    or frame["tail"] != (frame["ms"] > 8000)
                    or not 1 <= frame["qp"] <= 51 or not frame["bytes"]
                    or not -1 <= frame["text"] <= 1
                    or (frames and (frames[-1]["ms"] >= frame["ms"]
                                    or frames[-1]["ready_us"] > frame["ready_us"]))):
                raise ValueError("inconsistent frame metadata")
            frames.append(frame)
        elif line.startswith("STOP_BUDGET"):
            match = re.fullmatch(r"STOP_BUDGET skipped=(\d+) limited=(\d+)", line)
            if not active or not match or skipped is not None:
                raise ValueError("invalid STOP_BUDGET")
            skipped, limited = map(int, match.groups())
        elif line.startswith("STOP_END"):
            if (not active or line != f"STOP_END frames={len(frames)}"
                    or [f["ms"] for f in frames if f["key"]] != expected_keys):
                raise ValueError("incomplete STOP output")
            if require_origin and origin is None:
                raise ValueError("missing STOP_ORIGIN")
            run = dict(late=bool(active[0]), quarters=active[1], tail=bool(active[2]),
                       recovery_kbps=active[3], budget_skipped=skipped,
                       budget_limited=limited, frames=frames)
            if page is not None:
                run["page"] = page
            if ticks:
                run["cadence"] = cadence(ticks, drops + [f["ms"] for f in frames if not f["key"]])
                run["cadence"]["no_packet"] = len(drops)
            if origin is not None:
                run["origin"] = origin
            yield run
            active = None
    if active or expected_page is not None:
        raise ValueError("truncated STOP output")


def refinement_usage(run, limit_bytes):
    """Audit actual in-window delta bytes without editing the encoded sequence."""
    if limit_bytes < 0:
        raise ValueError("require a nonnegative refinement budget")
    spent = 0
    first_over_ms = None
    for frame in run["frames"]:
        if frame["key"] or frame["tail"]:
            continue
        spent += frame["bytes"]
        if spent > limit_bytes and first_over_ms is None:
            first_over_ms = frame["ms"]
    return dict(limit_bytes=limit_bytes, used_bytes=spent,
                over_bytes=max(0, spent - limit_bytes), first_over_ms=first_over_ms)


def send_window(result):
    """Account for all in-window payload in an estimate, including both IDRs."""
    deadline_us = (result["deadline_ms"] - result["offset_ms"]) * 1000
    frames = [frame for frame in result["frames"] if not frame["tail"]]
    slack_ms = round(result["deadline_ms"] - frames[-1]["finish_ms"], 3)
    key_bytes = total_bytes = 0
    min_kbps = 0
    for frame in reversed(frames):
        total_bytes += frame["bytes"]
        if frame["key"]:
            key_bytes += frame["bytes"]
        # No suffix can start before its first frame is ready. The tightest
        # suffix sets the constant FIFO rate, including any earlier backlog.
        left_us = deadline_us - frame["ready_us"]
        if left_us <= 0:
            min_kbps = None
        elif min_kbps is not None:
            min_kbps = max(min_kbps, (total_bytes * 8000 + left_us - 1) // left_us)
    return dict(key_bytes=key_bytes, refinement_bytes=total_bytes - key_bytes,
                total_bytes=total_bytes, slack_ms=slack_ms, min_kbps=min_kbps)


def text_quality(result, floor):
    """Hold each serialized in-window score until the next finish or deadline."""
    if not 0 <= floor <= 1:
        raise ValueError("require a text floor between 0 and 1")
    first = after_repeat = None
    duration = 0
    end = result["deadline_ms"]
    for frame in reversed(result["frames"]):
        if frame["tail"] or not frame["on_time"]:
            continue
        if frame["text"] >= floor:
            first = frame["finish_ms"]
            duration += end - first
        if frame["key"] and frame["ms"] > 0:
            # Only the second IDR or a subsequent delta can restore detail.
            after_repeat = first
        end = frame["finish_ms"]
    return dict(floor=floor, first_finish_ms=first, after_repeat_finish_ms=after_repeat,
                at_or_above_ms=round(duration, 3))


def projection(predicted, actual, start, kbps, deadline_ms):
    finish = start + predicted * 8000
    return dict(predicted_bytes=predicted, error_bytes=predicted - actual,
                predicted_finish_ms=round(finish / (1000 * kbps), 3),
                predicted_on_time=finish <= deadline_ms * 1000 * kbps)


def previous_size(run, previous, key, qp):
    """Audit one known matching pair in the synthetic six-page sequence."""
    page = run.get("page")
    if (page not in (2, 4, 6) or not previous or previous.get("page") != page - 1
            or previous["recovery_kbps"] != run["recovery_kbps"]):
        return None
    # A repeat key starts a different reference. The next encoded frame must
    # itself be the requested QP, even if a later frame would also match.
    frames = previous["frames"]
    for prior, delta in zip(frames, frames[1:]):
        if (prior["key"] and prior["ms"] == key["ms"] and prior["qp"] == 51
                and not delta["key"] and not delta["tail"] and delta["qp"] == qp):
            return (key["bytes"] * delta["bytes"] + prior["bytes"] - 1) // prior["bytes"]
    return None


def first_qp51(frames):
    """Describe the observed first delta. Only a fresh encode can test omission."""
    if len(frames) < 2:
        return None
    key, first = frames[:2]
    if (not key["key"] or key["qp"] != 51 or first["key"] or first["tail"]
            or first["qp"] != 51):
        return None
    follow = frames[2] if len(frames) > 2 else None
    if follow and (follow["key"] or follow["tail"]):
        follow = None
    return dict(first_ms=first["ms"], first_bytes=first["bytes"],
                first_on_time=first["on_time"],
                text_gain=round(first["text"] - key["text"], 5),
                next_delta_ms=follow["ms"] if follow else None,
                next_qp=follow["qp"] if follow else None,
                next_bytes=follow["bytes"] if follow else None,
                next_on_time=follow["on_time"] if follow else None)


def estimate(run, kbps, offset_ms=None, deadline_ms=10000, include_tail=False,
             *, qp43_audit=False, qp45_audit=False, qp46_audit=False, previous=None):
    """FIFO with a constant payload rate. No headers, loss, playout or RTT."""
    if "origin" in run:
        if offset_ms is not None:
            raise ValueError("cannot combine --offset-ms with STOP_ORIGIN")
        offset_ms = run["origin"]["input_ms"]
    elif offset_ms is None:
        offset_ms = 0
    if kbps <= 0 or not 0 <= offset_ms < deadline_ms:
        raise ValueError("require positive kbps and 0 <= offset < deadline")
    if include_tail and not run["tail"]:
        raise ValueError("tail requested for a run without --check-h264-stop-tail")
    frames = []
    last = None
    repeat_key = None
    # Scale microseconds by kbps to keep exact deadlines across queued frames.
    finish = 0
    for frame in run["frames"]:
        if frame["tail"] and not include_tail:
            continue
        ready = frame["ready_us"] + offset_ms * 1000
        start = max(ready * kbps, finish)
        finish = start + frame["bytes"] * 8000
        on_time = finish <= deadline_ms * 1000 * kbps
        finish_ms = round(finish / (1000 * kbps), 3)
        # The probe has an initial IDR and at most one repeated IDR.
        # Keep extra driver inputs outside the client recovery window.
        if frame["key"] and frames:
            repeat_key = dict(
                refinement_bytes_before=sum(f["bytes"] for f in frames if not f["key"]),
                refinement_bytes_after=0,
                queue_ms=round((start - ready * kbps) / (1000 * kbps), 3),
                finish_ms=finish_ms, first_refinement_ms=None,
                first_refinement_finish_ms=None)
        elif repeat_key is not None and not frame["tail"]:
            repeat_key["refinement_bytes_after"] += frame["bytes"]
            if repeat_key["first_refinement_ms"] is None:
                repeat_key["first_refinement_ms"] = frame["ms"]
                repeat_key["first_refinement_finish_ms"] = finish_ms
        output = dict(frame, finish_ms=finish_ms, on_time=on_time)
        # Compare only the first delta on the same reference. Keep the real
        # callback and FIFO start, and never charge the estimate to later frames.
        qp = frame["qp"]
        if (qp43_audit and qp == 43 and not frame["key"] and not frame["tail"]
                and len(frames) >= 2 and frames[-2]["key"] and not frames[-1]["key"]
                and not frames[-1]["tail"] and frames[-2]["qp"] == frames[-1]["qp"] == 51):
            key, first = frames[-2:]
            # Diagnostic baseline only. The queue already includes the first P51.
            available = max(0, (deadline_ms * 1000 * kbps - start) // 8000)
            comparison = projection(key["bytes"] * 2, frame["bytes"], start, kbps, deadline_ms)
            comparison.update(key_ms=key["ms"], key_bytes=key["bytes"],
                              first_ms=first["ms"], first_bytes=first["bytes"],
                              queue_ms=round((start - ready * kbps) / (1000 * kbps), 3),
                              available_bytes=available,
                              shortfall_bytes=max(0, frame["bytes"] - available),
                              text_gain=round(frame["text"] - first["text"], 5))
            output["qp43_audit"] = comparison
        audit = (qp45_audit and qp == 45) or (qp46_audit and qp == 46)
        if (audit and not frame["key"] and not frame["tail"]
                and frames and frames[-1]["key"] and frames[-1]["qp"] == 51):
            key = frames[-1]
            percent = 135 if qp == 45 else 125
            predicted = (key["bytes"] * percent + 99) // 100
            comparison = projection(predicted, frame["bytes"], start, kbps, deadline_ms)
            comparison.update(key_ms=key["ms"], key_bytes=key["bytes"])
            history = previous_size(run, previous, key, qp)
            if history is not None:
                comparison["history"] = projection(history, frame["bytes"], start, kbps, deadline_ms)
            output[f"qp{qp}_audit"] = comparison
        frames.append(output)
        if on_time:
            last = frame["text"]
    return dict(run, frames=frames, kbps=kbps, offset_ms=offset_ms, deadline_ms=deadline_ms,
                include_tail=include_tail, last_serialized_text=last, repeat_key=repeat_key,
                refinement_bytes=sum(f["bytes"] for f in frames if not f["key"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--kbps", type=int, required=True, help="assumed payload kbit/s")
    timing = parser.add_mutually_exclusive_group()
    timing.add_argument("--offset-ms", type=int, help="assumed delay for logs without STOP_ORIGIN")
    timing.add_argument("--require-origin", action="store_true",
                        help="require measured STOPACK to input delay in every run")
    parser.add_argument("--deadline-ms", type=int, default=10000)
    parser.add_argument("--include-tail", action="store_true")
    parser.add_argument("--qp51-audit", action="store_true",
                        help="measure the first QP 51 delta and its next same-reference output")
    parser.add_argument("--qp43-audit", action="store_true",
                        help="audit a QP 43 following a QP 51 key and one QP 51 delta")
    parser.add_argument("--qp45-audit", action="store_true",
                        help="compare first QP 45 deltas with 135%% of their QP 51 key")
    parser.add_argument("--qp46-audit", action="store_true",
                        help="compare first QP 46 deltas with 125%% of their QP 51 key")
    parser.add_argument("--send-window", action="store_true",
                        help="report in-window payload, time left and minimum FIFO kbit/s")
    parser.add_argument("--text-floor", type=float,
                        help="report when serialized text meets this SSIM and for how long")
    parser.add_argument("--refinement-budget-bytes", type=int,
                        help="audit total in-window delta bytes across keyframes")
    args = parser.parse_args()
    try:
        with args.log.open() as log:
            rows = []
            for run in scenarios(log, require_origin=args.require_origin):
                rows.append(estimate(run, args.kbps, args.offset_ms, args.deadline_ms,
                                     args.include_tail, qp43_audit=args.qp43_audit,
                                     qp45_audit=args.qp45_audit,
                                     qp46_audit=args.qp46_audit,
                                     previous=rows[-1] if rows else None))
        if not rows:
            raise ValueError("no complete STOP runs")
        if args.qp51_audit:
            for row in rows:
                row["qp51_audit"] = first_qp51(row["frames"])
        if args.send_window:
            for row in rows:
                row["send_window"] = send_window(row)
        if args.text_floor is not None:
            for row in rows:
                row["text_quality"] = text_quality(row, args.text_floor)
        if args.refinement_budget_bytes is not None:
            for row in rows:
                row["refinement_budget"] = refinement_usage(row, args.refinement_budget_bytes)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(json.dumps(rows))


if __name__ == "__main__":
    main()
