"""Shared Linux long-call options and evidence checks. No desktop dependencies."""
import json
from pathlib import Path
from statistics import median

PROMPT_SECONDS = 1800
GRACE_SECONDS = 300
FILE_OVERLAPS = ("withdraw-first", "continue-first", "offer-during", "expire")

RESOURCE_KEYS = ("rss_kib", "anon_kib", "threads", "fds")


def add_options(parser, *, direct=False):
    duration = parser.add_mutually_exclusive_group()
    duration.add_argument("--hold", type=int, default=0, help="Seconds of stationary sharing")
    if direct:
        duration.add_argument("--motion", type=int, default=0, help="Seconds of alternating motion")
        parser.add_argument("--file-overlap", choices=FILE_OVERLAPS,
                            help="Keep a Viewer file offer pending at the first reminder")
    duration.add_argument("--expire", action="store_true",
                          help="Leave the first continue prompt unanswered and verify natural exit")
    parser.add_argument("--reminder-minutes", type=int, choices=(15, 30, 60), default=30,
                        help="Set the reminder interval in the private test profile")
    parser.add_argument("--renewals", type=int, default=0,
                        help="Explicit number of expected local confirmations on private Xvfb")


def configure_reminder(directory, minutes):
    if minutes == 30:
        return
    path = Path(directory) / "wRD" / "settings.json"
    path.parent.mkdir(exist_ok=True)
    path.write_text(json.dumps({"schemaVersion": 1, "language": "zh-CN",
                                "host": {"reminderMinutes": minutes}}))


def describe(hold, motion, expire, renewals, messages, interval=PROMPT_SECONDS):
    """Use the same contract for argument parsing and offline validation."""
    if type(interval) is not int or interval not in (900, 1800, 3600):
        raise ValueError("Invalid reminder interval")
    duration = hold or motion
    direct = messages is not None
    if (hold and motion) or (motion and not direct) or (expire and duration):
        raise ValueError("Select only one of --hold, --motion or --expire")
    if not all(type(n) is int and n >= 0 for n in (hold, motion, renewals)):
        raise ValueError("Durations and confirmation counts must be non-negative integers")
    if direct and not 0 <= messages <= 100:
        raise ValueError("Message count must be between 0 and 100")
    if expire:
        if renewals or messages:
            raise ValueError("Expiry cannot be combined with confirmations or messages")
    elif duration >= interval and not renewals:
        raise ValueError("For a long call specify --renewals COUNT or use --expire")
    elif renewals:
        if not renewals * interval < duration <= (renewals + 1) * interval:
            raise ValueError("Expected confirmation count does not match the duration")
        if direct and messages < 2:
            raise ValueError("Long direct calls require at least two final chat receipts")
    elif not duration:
        return {}
    return dict(entry="direct" if direct else "launcher",
                scenario="expire" if expire else "motion" if motion else "hold",
                renewals=renewals)


def settings(parser, args):
    try:
        plan = describe(args.hold, getattr(args, "motion", 0), args.expire, args.renewals,
                        getattr(args, "messages", None), args.reminder_minutes * 60)
        if plan:
            plan["prompt_seconds"] = args.reminder_minutes * 60
        if getattr(args, "file_overlap", None):
            check_overlap(args.file_overlap, plan.get("scenario"), args.renewals)
            plan["file_overlap"] = args.file_overlap
        return plan
    except ValueError as exc:
        parser.error(str(exc))


def check_overlap(mode, scenario, renewals):
    if mode not in FILE_OVERLAPS:
        raise ValueError("Unknown file overlap mode")
    if mode == "expire":
        if scenario != "expire":
            raise ValueError("Use --file-overlap expire with --expire")
    elif scenario != "hold" or renewals != 1:
        raise ValueError("File overlap requires --hold and --renewals 1")


def valid_resources(item):
    if not isinstance(item, dict):
        return False
    # Older logs omit swap and some kernels do not expose VmSwap.
    swap = item.get("swap_kib")
    if swap is not None and (type(swap) is not int or swap < 0):
        return False
    return all(type(item.get(key)) is int and item[key] >= 0 for key in RESOURCE_KEYS)


def valid_round(start, rows, passed):
    """Validate one ordered lifecycle and the independent minute/animation samples."""
    direct = start.get("entry") == "direct"
    expire = start.get("scenario") == "expire"
    hold, motion = start.get("hold", 0), start.get("motion", 0)
    interval = start.get("prompt_seconds", PROMPT_SECONDS)
    duration = interval + GRACE_SECONDS if expire else hold or motion
    renewals = start["renewals"]
    messages = start.get("messages", 0)
    if not rows or rows[0]["event"] != "first_frame" or renewals > len(rows):
        return False

    before = -1
    samples = segments = 0
    milestones = []
    for row in rows:
        t = row.get("seconds", -1)
        if (not 0 <= t or t < before or row.get("round") != passed["round"]
                or row.get("host_index") != passed["host_index"]):
            return False
        before = t
        event = row["event"]
        if event == "connected":
            if abs(t - samples * 60) > 15:
                return False
            resources = [row.get("host"), row.get("viewer")]
            if not direct:
                resources.extend(row.get("launchers", []))
            if len(resources) != (2 if direct else 4) or not all(map(valid_resources, resources)):
                return False
            samples += 1
        elif event == "motion_segment":
            if (not motion or abs(t - (segments * 30 + 20)) > 10
                    or row.get("encoded", 0) <= 0 or row.get("painted", 0) <= 0):
                return False
            segments += 1
        else:
            milestones.append(row)
    if (samples != (duration - int(expire)) // 60 + 1
            or segments != (motion + 10) // 30):
        return False

    expected = ["first_frame"]
    if direct:
        expected.append("input_received")
    overlap = start.get("file_overlap")
    if overlap and overlap != "offer-during":
        expected += ["file_pending", "input_paused"]
    for _ in range(renewals + int(expire)):
        expected.append("prompt")
        if direct:
            expected.append("input_paused")
        if overlap:
            if overlap == "offer-during":
                expected += ["file_pending", "input_paused"]
            expected.append("overlap")
            if expire:
                expected += ["both_pending", "input_paused"]
            elif overlap == "withdraw-first":
                expected += ["file_withdrawn", "input_paused"]
        if not expire:
            expected.append("continued")
            if overlap and overlap != "withdraw-first":
                expected += ["input_paused", "file_withdrawn"]
            if direct:
                expected.append("input_received")
    if expire:
        expected.append("expired")
    else:
        expected += ["duration_reached"] + ["receipt"] * messages + ["disconnect_requested"]
    expected.append("reaped")
    if overlap:
        expected.append("file_not_saved")
    if not direct:
        expected += ["home_old_code_invalid", "new_code_revoked"]
    if [e["event"] for e in milestones] != expected:
        return False

    confirmed = prompt = receipts = 0
    for row in milestones:
        t, event = row["seconds"], row["event"]
        if event == "first_frame" and t != 0:
            return False
        if event == "prompt":
            if not -20 <= t - confirmed - interval <= 30:
                return False
            prompt = t
        if event == "both_pending" and not GRACE_SECONDS - 31 <= t - prompt < GRACE_SECONDS:
            return False
        if event == "continued":
            if t - prompt >= GRACE_SECONDS:
                return False
            confirmed = t
        if event == "expired":
            if not -20 <= t - prompt - GRACE_SECONDS <= 40:
                return False
            if "reaped" not in (row.get("host_state"), row.get("viewer_state")):
                return False
        if event == "duration_reached" and t < duration:
            return False
        if event == "receipt":
            receipts += 1
            if row.get("sequence") != receipts:
                return False
    return True


def resource_delta(samples, passed):
    """Compare two non-overlapping windows, keeping roles and launchers separate."""
    def change(series):
        def delta(values):
            return median(values[-5:]) - median(values[5:10])

        result = {key: delta([row[key] for row in series]) for key in RESOURCE_KEYS}
        # A zero delta can hide swap activity between the comparison windows.
        swap = [row.get("swap_kib") for row in series]
        if None in swap:
            result.update(swap_kib=None, swap_peak_kib=None, anon_swap_kib=None)
        else:
            # The two medians can come from different minutes. Pair first.
            totals = [row["anon_kib"] + row["swap_kib"] for row in series]
            result.update(swap_kib=delta(swap), swap_peak_kib=max(swap),
                          anon_swap_kib=delta(totals))
        return result

    result = dict(round=passed["round"], host_index=passed["host_index"])
    for role in ("host", "viewer"):
        result[role] = change([sample[role] for sample in samples])
    if "launchers" in samples[0]:
        result["launchers"] = [change([sample["launchers"][i] for sample in samples])
                               for i in range(2)]
    return result


def check_endurance(result, events):
    start = events[0]
    if "scenario" not in start:
        # Legacy short runs are still useful. A generic pass cannot prove renewal.
        if (max(start.get("motion", 0), start.get("hold", 0)) >= PROMPT_SECONDS
                or "entry" in start or "renewals" in start or "file_overlap" in start):
            result["complete"] = False
            result["missing_scenario"] = True
        return
    try:
        plan = describe(start.get("hold", 0), start.get("motion", 0),
                        start["scenario"] == "expire", start.get("renewals"), start.get("messages"),
                        start.get("prompt_seconds", PROMPT_SECONDS))
        if "file_overlap" in start:
            if start.get("entry") != "direct":
                raise ValueError("Only direct calls have a file offer")
            check_overlap(start["file_overlap"], start["scenario"], start["renewals"])
    except ValueError:
        result["complete"] = False
        return
    if not plan or any(start.get(key) != value for key, value in plan.items()):
        result["complete"] = False
        return
    result.update(prompt_seconds=start.get("prompt_seconds", PROMPT_SECONDS),
                  scenario=start["scenario"], entry=start.get("entry"),
                  continued=sum(r["event"] == "continued" for r in events),
                  expired=sum(r["event"] == "expired" for r in events),
                  samples=sum(r["event"] == "connected" for r in events),
                  segments=sum(r["event"] == "motion_segment" for r in events))
    if "file_overlap" in start:
        result.update(file_overlap=start["file_overlap"],
                      overlaps=sum(r["event"] == "overlap" for r in events),
                      withdrawals=sum(r["event"] == "file_withdrawn" for r in events))
    begin = 1
    for i, row in enumerate(events):
        if row["event"] == "passed":
            rows = events[begin:i]
            if not valid_round(start, rows, row):
                result["complete"] = False
            else:
                samples = [e for e in rows if e["event"] == "connected"]
                if len(samples) >= 15:
                    result.setdefault("resource_deltas", []).append(resource_delta(samples, row))
            begin = i + 1
    result["complete"] &= begin == len(events) - 1
