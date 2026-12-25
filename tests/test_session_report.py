import unittest

from session_endurance import describe
from session_report import distribution, summary


def timed_call(*, launcher=False, expire=False, duration=2160, moving=False, interval=1800):
    count = 0 if expire else (duration - 1) // interval
    header = dict(event="start", rounds=1, entry="launcher" if launcher else "direct",
                  scenario="expire" if expire else "motion" if moving else "hold", renewals=count,
                  hold=0 if expire or moving else duration)
    if interval != 1800:
        header["prompt_seconds"] = interval
    result = dict(event="passed", round=1, host_index=0)
    if launcher:
        result.update(connect_ms=1100, launchers=[{}, {}])
    else:
        header.update(directions=1, messages=0 if expire else 2, motion=duration if moving else 0)
        result.update(messages=header["messages"])
    events = [header]

    def emit(name, when, **data):
        events.append(dict(event=name, seconds=when, round=1, host_index=0, **data))

    emit("first_frame", 0)
    if not launcher:
        emit("input_received", 2)
    for n in range(count + int(expire)):
        start = (interval + 4) * n
        emit("prompt", start + interval - 1)
        if not launcher:
            emit("input_paused", start + interval + 1)
        if expire:
            emit("expired", interval + 300, host_state="reaped", viewer_state="awaiting_reap")
        else:
            emit("continued", start + interval + 3)
            if not launcher:
                emit("input_received", start + interval + 4)
    if moving:
        for second in range(20, duration + 1, 30):
            emit("motion_segment", second, encoded=300, painted=20)
    if not expire:
        emit("duration_reached", duration)
        if not launcher:
            emit("receipt", duration + 2, sequence=1)
            emit("receipt", duration + 4, sequence=2)
        emit("disconnect_requested", duration + 5)
    end = interval + 301 if expire else duration + 6
    emit("reaped", end)
    if launcher:
        emit("home_old_code_invalid", end + 1)
        emit("new_code_revoked", end + 2)
    sample = dict(rss_kib=120000, anon_kib=50000, threads=10, fds=20)
    for second in range(0, interval + 300 if expire else duration + 1, 60):
        emit("connected", second, host=sample, viewer=sample,
             **(dict(launchers=[sample, sample]) if launcher else {}))
    return [header, *sorted(events[1:], key=lambda r: r["seconds"]), result,
            dict(event="complete")]


def overlap_call(mode):
    events = timed_call(expire=mode == "expire", interval=900, duration=995)
    events[0]["file_overlap"] = mode

    def insert_after(anchor, *names):
        i = next(i for i, row in enumerate(events) if row["event"] == anchor)
        template = events[i]
        events[i+1:i+1] = [dict(template, event=name) for name in names]

    if mode == "offer-during":
        insert_after("input_paused", "file_pending", "input_paused", "overlap")
    else:
        insert_after("input_paused", "overlap")
        previous = next(i for i, row in enumerate(events) if row["event"] == "prompt")
        events[previous:previous] = [dict(events[previous], event=name, seconds=870)
                                    for name in ("file_pending", "input_paused")]
    if mode == "expire":
        previous = next(i for i, row in enumerate(events) if row["event"] == "expired")
        events[previous:previous] = [dict(events[previous], event=name, seconds=1170)
                                    for name in ("both_pending", "input_paused")]
    elif mode == "withdraw-first":
        insert_after("overlap", "file_withdrawn", "input_paused")
    else:
        insert_after("continued", "input_paused", "file_withdrawn")
    insert_after("reaped", "file_not_saved")
    return events


class SessionReportTest(unittest.TestCase):
    def test_file_overlap_evidence(self):
        for mode in ("withdraw-first", "continue-first", "offer-during", "expire"):
            events = overlap_call(mode)
            result = summary(events)
            self.assertTrue(result["complete"], mode)
            self.assertEqual((result["file_overlap"], result["overlaps"]), (mode, 1))
            self.assertEqual(result["withdrawals"], int(mode != "expire"))
            for i, row in enumerate(events[1:-2], 1):
                if row["event"] != "connected":
                    with self.subTest(mode=mode, missing=row["event"]):
                        self.assertFalse(summary(events[:i] + events[i+1:])["complete"])
                        self.assertFalse(summary(events[:i] + [row] + events[i:])["complete"])
            for other in ("withdraw-first", "continue-first", "offer-during", "expire", "unknown"):
                if other != mode:
                    events[0]["file_overlap"] = other
                    self.assertFalse(summary(events)["complete"])

    def test_file_pause_cannot_be_replaced_by_early_resume(self):
        for mode in ("withdraw-first", "continue-first", "offer-during", "expire"):
            events = overlap_call(mode)
            for row in events:
                if row["event"] == "input_paused":
                    row["event"] = "input_received"
                    self.assertFalse(summary(events)["complete"])
                    row["event"] = "input_paused"

    def test_file_overlap_cannot_be_inferred(self):
        ordinary = timed_call()
        ordinary[0]["file_overlap"] = "continue-first"
        self.assertFalse(summary(ordinary)["complete"])
        events = overlap_call("withdraw-first")
        del events[0]["file_overlap"]
        self.assertFalse(summary(events)["complete"])

    def test_file_expiry_requires_late_observation(self):
        events = overlap_call("expire")
        check = next(row for row in events if row["event"] == "both_pending")
        check["seconds"] = 1145
        self.assertFalse(summary(events)["complete"])

    def test_file_dialog_cannot_delay_minute_sample(self):
        events = overlap_call("offer-during")
        sample = next(row for row in events if row["event"] == "connected"
                      and row["seconds"] == 900)
        for seconds, valid in ((901, True), (915, True), (915.29, False), (950, False)):
            sample["seconds"] = seconds
            events[1:-2] = sorted(events[1:-2], key=lambda row: row["seconds"])
            self.assertEqual(summary(events)["complete"], valid)

    def test_file_overlap_requires_direct_timed_call(self):
        for events in (timed_call(launcher=True), timed_call(moving=True),
                       timed_call(duration=15), timed_call(duration=4300)):
            events[0]["file_overlap"] = "continue-first"
            self.assertFalse(summary(events)["complete"])

    def test_reminder_intervals(self):
        for interval in (900, 1800, 3600):
            for expire in (False, True):
                events = timed_call(expire=expire, interval=interval, duration=2 * interval + 80)
                report = summary(events)
                self.assertTrue(report["complete"])
                self.assertEqual(report["prompt_seconds"], interval)
                for other in (0, 400, "900", True, 900 if interval != 900 else 3600):
                    events[0]["prompt_seconds"] = other
                    self.assertFalse(summary(events)["complete"])

    def test_required_evidence(self):
        for launcher in (True, False):
            for expire in (True, False):
                events = timed_call(launcher=launcher, expire=expire)
                self.assertTrue(summary(events)["complete"])
                self.assertEqual(summary(events)["continued"], int(not expire))
                for i, row in enumerate(events[1:-2], 1):
                    with self.subTest(launcher=launcher, expire=expire, event=row["event"]):
                        self.assertFalse(summary(events[:i] + events[i+1:])["complete"])
                        self.assertFalse(summary(events[:i] + [row] + events[i:])["complete"])

    def test_motion_and_multiple_confirmations(self):
        events = timed_call(duration=7200, moving=True)
        result = summary(events)
        self.assertTrue(result["complete"])
        self.assertEqual((result["continued"], result["segments"], result["samples"]),
                         (3, 240, 121))
        segment = next(e for e in events if e["event"] == "motion_segment")
        segment["painted"] = 0
        self.assertFalse(summary(events)["complete"])
        for launcher in (True, False):
            events = timed_call(launcher=launcher, duration=28800)
            self.assertTrue(summary(events)["complete"])
            self.assertEqual(summary(events)["continued"], 15)
            self.assertFalse(summary([r for r in events if r["event"] != "continued"])["complete"])

    def test_timed_rounds_are_independent(self):
        events = timed_call()
        events[0]["directions"] = 2
        reverse = [dict(row, host_index=1) for row in events[1:-1]]
        combined = events[:-1] + reverse + events[-1:]
        self.assertTrue(summary(combined)["complete"])
        reverse[2]["host_index"] = 0
        self.assertFalse(summary(combined)["complete"])

    def test_resource_windows_and_roles(self):
        events = timed_call(launcher=True)
        samples = [e for e in events if e["event"] == "connected"]
        for index, row in enumerate(samples):
            row["viewer"] = dict(row["viewer"], anon_kib=index * 2)
            row["launchers"][0] = dict(row["launchers"][0], fds=30 - index // 10)
        samples[-1]["viewer"]["anon_kib"] = 10**6
        delta, = summary(events)["resource_deltas"]
        self.assertEqual(delta["viewer"]["anon_kib"], (34 - 7) * 2)
        self.assertEqual(delta["host"]["anon_kib"], 0)
        self.assertEqual([r["fds"] for r in delta["launchers"]], [-3, 0])
        del samples[1]["viewer"]["anon_kib"]
        self.assertFalse(summary(events)["complete"])

    def test_swap_windows_and_peak_by_process(self):
        events = timed_call(launcher=True)
        samples = [e for e in events if e["event"] == "connected"]
        for i, row in enumerate(samples):
            row["host"] = dict(row["host"], swap_kib=0)
            row["viewer"] = dict(row["viewer"], swap_kib=i * 4, anon_kib=50000 - i * 4)
            a, b = row["launchers"]
            row["launchers"] = [dict(a, swap_kib=160 if i == 20 else 0), dict(b, swap_kib=80)]
        samples[-1]["viewer"]["swap_kib"] = 8192
        delta, = summary(events)["resource_deltas"]
        self.assertEqual(delta["viewer"]["anon_kib"], -(34 - 7) * 4)
        self.assertEqual(delta["viewer"]["swap_kib"], (34 - 7) * 4)
        self.assertEqual(delta["viewer"]["swap_peak_kib"], 8192)
        self.assertEqual(delta["viewer"]["anon_swap_kib"], 0)
        self.assertEqual(delta["host"]["anon_swap_kib"], 0)
        self.assertEqual([p["anon_swap_kib"] for p in delta["launchers"]], [0, 0])
        self.assertEqual(delta["host"]["swap_kib"], 0)
        self.assertEqual(delta["host"]["swap_peak_kib"], 0)
        self.assertEqual([p["swap_kib"] for p in delta["launchers"]], [0, 0])
        self.assertEqual([p["swap_peak_kib"] for p in delta["launchers"]], [160, 80])

    def test_pair_anonymous_and_swap_before_taking_medians(self):
        events = timed_call()
        samples = [e for e in events if e["event"] == "connected"]
        for row in samples:
            row["host"] = dict(row["host"], anon_kib=100, swap_kib=0)
        # Neither component changes at the median, but their sum does.
        for row, anon, swap in zip(samples[-5:], [140, 100, 100, 90, 110], [0, 0, 10, 20, 0]):
            row["host"].update(anon_kib=anon, swap_kib=swap)
        delta, = summary(events)["resource_deltas"]
        self.assertEqual(delta["host"]["anon_kib"], 0)
        self.assertEqual(delta["host"]["swap_kib"], 0)
        self.assertEqual(delta["host"]["anon_swap_kib"], 10)
        del samples[16]["host"]["swap_kib"]
        delta, = summary(events)["resource_deltas"]
        self.assertIsNone(delta["host"]["anon_swap_kib"])

    def test_unknown_swap_is_not_zero(self):
        legacy = summary(timed_call(launcher=True))
        self.assertTrue(legacy["complete"])
        self.assertIsNone(legacy["last_launchers"][0]["swap_kib"])
        self.assertIsNone(legacy["resource_deltas"][0]["launchers"][1]["swap_kib"])
        events = timed_call()
        samples = [e for e in events if e["event"] == "connected"]
        for row in samples:
            row["host"] = dict(row["host"], swap_kib=0)
        samples[7]["host"]["swap_kib"] = None
        result = summary(events)
        self.assertTrue(result["complete"])
        delta, = result["resource_deltas"]
        for role in ("host", "viewer"):
            self.assertIsNone(delta[role]["swap_kib"])
            self.assertIsNone(delta[role]["swap_peak_kib"])
            self.assertIsNone(delta[role]["anon_swap_kib"])
            self.assertEqual(delta[role]["anon_kib"], 0)
        for value in (-1, "0", False, 1.5):
            with self.subTest(value=value):
                samples[7]["host"]["swap_kib"] = value
                self.assertFalse(summary(events)["complete"])

    def test_confirmations_require_explicit_matching_duration(self):
        for args in [(2160, 0, False, 0, None), (0, 7200, False, 1, 2),
                     (0, 0, True, 1, None), (0, 0, True, 0, 2),
                     (2160, 0, False, 1, 0), (0, 30, False, 1, 2)]:
            with self.subTest(args=args), self.assertRaises(ValueError):
                describe(*args)
        self.assertEqual(describe(0, 0, False, 0, None), {})
        self.assertEqual(describe(0, 0, True, 0, 0)["scenario"], "expire")

    def test_false_success(self):
        for name, changes in (("prompt", dict(seconds=60)),
                              ("duration_reached", dict(seconds=2159)),
                              ("receipt", dict(sequence=2)),
                              ("continued", dict(host_index=1)),
                              ("expired", dict(seconds=2010)),
                              ("expired", dict(host_state="running", viewer_state="running")),
                              ("expired", dict(event="forced_cleanup"))):
            events = timed_call(expire=name == "expired")
            next(e for e in events if e["event"] == name).update(changes)
            self.assertFalse(summary(events)["complete"])
        events = timed_call()
        events[0]["renewals"] = 0
        self.assertFalse(summary(events)["complete"])
        # Legacy long runs had no scenario declaration. A generic passed record
        # cannot establish that any confirmation or natural expiry took place.
        first = dict(event="start", rounds=1, directions=1, motion=28800, messages=2)
        self.assertFalse(summary([first, *events[-2:]])["complete"])

    def test_counts_and_order(self):
        events = [dict(event="start", rounds=1, messages=6, directions=2),
                  dict(event="passed", round=1, host_index=0, messages=6),
                  dict(event="passed", round=1, host_index=1, messages=6),
                  dict(event="complete")]
        self.assertTrue(summary(events)["complete"])
        self.assertEqual(summary(events)["receipts"], 12)
        self.assertFalse(summary(events[:-1])["complete"])
        self.assertFalse(summary([*events[:2], events[1], events[3]])["complete"])
        self.assertFalse(summary([*events[:3], dict(event="failed"), events[3]])["complete"])
        events[2]["messages"] -= 1
        self.assertFalse(summary(events)["complete"])

    def test_playback_never_enables_capture(self):
        start = dict(event="start", rounds=1, messages=0, directions=1, playback="off")
        row = dict(event="passed", round=1, host_index=0, messages=0)
        events = [start, row, dict(event="complete")]
        self.assertFalse(summary(events)["complete"])
        row["audio"] = ["AUDIO_UNAVAILABLE"]
        self.assertTrue(summary(events)["complete"])
        for mode in ("default", "on"):
            start["playback"] = mode
            row["audio"] = ["AUDIO_READY"]
            self.assertTrue(summary(events)["complete"])
            row["audio"].append("AUDIO_ON")
            self.assertFalse(summary(events)["complete"])

    def test_no_percentile_for_small_samples(self):
        self.assertNotIn("p95", distribution(range(19)))
        self.assertEqual(distribution(range(1, 21))["p95"], 19)

    def test_fixed_av1_trial_requires_matching_evidence(self):
        pair = ["relay", "relay", "tcp"]
        start = dict(event="start", modes=["default"], rounds=1, interrupt=False,
                     transport="tcp", limit_kbps=1575, binaries=["one", "one"], av1_repeat_trial="B")
        passed = dict(event="passed", tag="001-01-default", mode="default", route="tcp",
                      ice=dict(host=pair, viewer=pair), samples=10, frames=30, paint_samples=10,
                      first_limit=1575000, median_motion_fps=10, codec="AV1", backend="libaom",
                      trial_active_samples=9, trial_extensions=12)

        def report(**changes):
            return summary([start, dict(passed, **changes), dict(event="complete")])

        self.assertTrue(report()["complete"])
        self.assertEqual(report()["av1_repeat_trial"], "B")
        for key, value in (("trial_extensions", 0), ("trial_active_samples", 0),
                           ("trial_active_samples", 10), ("backend", "hardware")):
            self.assertFalse(report(**{key: value})["complete"])
        start["binaries"][1] = "two"
        self.assertFalse(report()["complete"])
        start["binaries"][1] = "one"
        start["av1_repeat_trial"] = "A"
        self.assertFalse(report()["complete"])
        self.assertTrue(report(trial_extensions=0, trial_active_samples=0)["complete"])
        del start["av1_repeat_trial"]
        self.assertFalse(report()["complete"])

    def test_tls_443_requires_client_sockets_and_active_viewer(self):
        pair = ["relay", "relay", "tls"]
        start = dict(event="start", rounds=1, modes=["default"], interrupt=False,
                     transport="tls", tls_port=443, limit_kbps=12000)
        passed = dict(event="passed", tag="001-01-default", mode="default", route="tls",
                      ice=dict(host=pair, viewer=pair), samples=10, frames=30, paint_samples=9,
                      first_limit=5500000, median_motion_fps=10, first_frame=True, moving_paints=7,
                      client_ports=dict(host=443, viewer=443), udp_blocked=True)

        def complete(**changes):
            return summary([start, dict(passed, **changes), dict(event="complete")])["complete"]

        self.assertTrue(complete())
        for field, value in (("client_ports", dict(host=443)),
                             ("client_ports", dict(host=443, viewer=5349)),
                             ("udp_blocked", False), ("first_frame", False),
                             ("moving_paints", 1), ("median_motion_fps", 0)):
            self.assertFalse(complete(**{field: value}))
        start.update(prefer_codec="vp9", expect_software=True)
        passed.update(codec="VP9", backend="libvpx", vp9_decoded=True)
        self.assertTrue(complete())
        self.assertFalse(complete(vp9_decoded=False))
        self.assertFalse(complete(backend="libaom"))
        self.assertFalse(complete(codec="AV1"))
        self.assertTrue(complete(vp9_decoder="VA-API"))
        self.assertFalse(complete(vp9_decoder="unknown"))
        hardware = dict(backend="hardware", encoder_path="vea", vp9_decoder="libvpx")
        self.assertFalse(complete(**hardware))
        start["expect_software"] = False
        self.assertTrue(complete(**hardware))
        self.assertFalse(complete(backend="hardware", encoder_path="vea"))
        self.assertFalse(complete(**dict(hardware, encoder_path="unknown")))
        self.assertFalse(complete(**dict(hardware, vp9_decoded=False)))
        start["expect_software"] = True
        start.pop("prefer_codec")
        self.assertTrue(complete())
        self.assertFalse(complete(vp9_decoded=False))
        del start["tls_port"]
        self.assertFalse(complete())

    def test_relay_requires_both_ice_records_and_correct_budget(self):
        for transport, cap in (("udp", 12000000), ("tcp", 5500000), ("tls", 5500000)):
            start = dict(event="start", rounds=1, modes=["default"], interrupt=False,
                         transport=transport, limit_kbps=12000)
            pair = ["relay", "relay", transport]
            passed = dict(event="passed", tag="001-01-default", mode="default",
                          route=transport, ice=dict(host=pair, viewer=pair),
                          median_motion_fps=12, frames=5, samples=3, paint_samples=4,
                          first_limit=cap, codec="H264", backend="hardware", encoder_path="native")

            def complete(**changes):
                return summary([start, dict(passed, **changes), dict(event="complete")])["complete"]

            self.assertTrue(complete())
            self.assertFalse(complete(ice=dict(host=pair)))
            self.assertFalse(complete(ice=dict(host=["host", "relay", transport], viewer=pair)))
            self.assertFalse(complete(route="direct"))
            self.assertFalse(complete(samples=1))
            self.assertFalse(complete(frames=0))
            self.assertFalse(complete(paint_samples=0))
            start["expect_hardware"] = "native"
            self.assertTrue(complete())
            self.assertFalse(complete(encoder_path="vea"))
            self.assertFalse(complete(backend="OpenH264"))
            del start["expect_hardware"]
            start["receive_mbps"] = 2
            self.assertFalse(complete())
            self.assertTrue(complete(first_limit=2000000))
            start.update(expect_ignored_limit=True, versions={"viewer": "2.3.9"})
            self.assertFalse(complete())
            start["versions"]["viewer"] = "2.3.8"
            self.assertTrue(complete())
            self.assertFalse(complete(first_limit=2000000))
            start.update(override_receive_mbps=20, h264_only=True)
            self.assertFalse(complete())
            start["override_receive_mbps"] = 5
            self.assertTrue(complete())
            self.assertFalse(complete(first_limit=5000000))
            del start["expect_ignored_limit"]
            self.assertTrue(complete(first_limit=5000000))
            self.assertFalse(complete(first_limit=5000000, codec="AV1"))
            self.assertFalse(complete(first_limit=2000000))
            start["override_receive_mbps"] = 2
            self.assertFalse(complete(first_limit=2000000))
            del start["override_receive_mbps"]
            start.update(limit_kbps=3200, receive_mbps=10, legacy_signaling_version="1.3.1")
            self.assertFalse(complete(first_limit=3200000))
            del start["legacy_signaling_version"]
            self.assertTrue(complete(first_limit=3200000))
            passed.update(first_limit=3200000, backend="OpenH264", encoder_path=None)
            start["expect_software"] = True
            self.assertFalse(complete())
            reason = dict(encoder="unsupported-profile")
            self.assertTrue(complete(fallback=reason))
            self.assertFalse(complete(fallback=reason, backend="libaom"))
            self.assertFalse(complete(fallback=dict(vea="unsupported-profile")))
            self.assertFalse(complete(fallback=dict(encoder="unknown")))

    def test_feedback_request_and_observation(self):
        pair = ["relay", "relay", "tcp"]
        start = dict(event="start", transport="tcp", rounds=1, modes=["on-feedback"],
                     interrupt=False, limit_kbps=12000)
        row = dict(event="passed", tag="001-01-on-feedback", mode="on-feedback",
                   route="tcp", ice=dict(host=pair, viewer=pair), median_motion_fps=15,
                   samples=10, frames=120, paint_samples=10, cuts=1, raises=2,
                   feedback_sequences=0, capture_samples=0)
        events = [start, row, dict(event="complete")]
        result = summary(events)
        self.assertTrue(result["complete"])
        self.assertEqual(result["video_counts"]["on-feedback"]["feedback_sequences"], 0)
        row["capture_samples"] = 5
        self.assertFalse(summary(events)["complete"])
        row["feedback_sequences"] = 6
        self.assertTrue(summary(events)["complete"])
        for bad in (dict(raises=10), dict(cuts=-1), dict(feedback_sequences=None)):
            self.assertFalse(summary([start, dict(row, **bad), events[-1]])["complete"])
        start["modes"] = ["on"]
        row.update(mode="on", tag="001-01-on")
        self.assertFalse(summary(events)["complete"])

    def test_legacy_override_requires_route_extension_in_observe(self):
        pair = ["relay", "relay", "tcp"]
        start = dict(event="start", transport="tcp", rounds=1, modes=["observe"], interrupt=False,
                     versions={"viewer": "2.3.8"}, limit_kbps=12000, receive_mbps=2,
                     override_receive_mbps=5, h264_only=True)
        row = dict(event="passed", tag="001-01-observe", mode="observe", codec="H264",
                   route="tcp", ice=dict(host=pair, viewer=pair), median_motion_fps=10,
                   samples=4, frames=20, paint_samples=4, first_limit=5000000)
        events = [start, row, dict(event="complete")]
        self.assertTrue(summary(events)["complete"])
        row["first_limit"] = 5500000
        self.assertFalse(summary(events)["complete"])
        start["expect_ignored_limit"] = True
        self.assertFalse(summary(events)["complete"])

    def test_interruption_requires_ice_before_exit(self):
        pair = ["relay", "relay", "tcp"]
        events = [dict(event="start", transport="tcp", rounds=1, modes=["default"], interrupt=True),
                  dict(event="disconnected", tag="001-01-default", elapsed_ms=10000,
                       route="tcp", ice=dict(host=pair, viewer=pair)), dict(event="complete")]
        self.assertTrue(summary(events)["complete"])
        events[1]["ice"]["viewer"] = ["relay", "relay", "udp"]
        self.assertFalse(summary(events)["complete"])

    def test_abba(self):
        modes = ["default", "on", "on", "default"]
        events = [dict(event="start", rounds=1, modes=modes, interrupt=False)]
        for i, mode in enumerate(modes):
            events.append(dict(event="passed", tag=f"001-{i+1:02}-{mode}",
                               mode=mode, median_motion_fps=14+i))
        events.append(dict(event="complete"))
        self.assertTrue(summary(events)["complete"])
        self.assertEqual(summary(events)["paint_fps"]["on"]["median"], 15.5)
        events[2], events[3] = events[3], events[2]
        self.assertFalse(summary(events)["complete"])


if __name__ == "__main__":
    unittest.main()
