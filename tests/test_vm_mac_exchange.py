"""Offline checks for the VM and Mac exchange evidence."""
import unittest

from verify_vm_mac_exchange import check_cleanup, review, review_case
from vm_mac_exchange import (Exchange, check_chat, check_disk, check_offer, check_overlap,
                             expected_file, plan)
from vm_mac_regression import Incomplete


class ExchangeTest(unittest.TestCase):
    def test_plan(self):
        cases = list(plan())
        self.assertEqual(14, len(set(c.label for c in cases)))
        for version in ("159", "138"):
            self.assertEqual({(host, mode) for host in ("win", "mac")
                              for mode in ("renew", "expire")},
                             {(c.host, c.mode) for c in cases if c.version == version and c.timer})

    def test_file_identity(self):
        proof = expected_file("win", "abcd0101")
        check_disk(proof, proof)
        self.assertEqual(731033, proof["size"])
        self.assertRaises(Incomplete, check_disk, proof, expected_file("mac", "abcd0101"))
        self.assertRaises(Incomplete, check_disk, proof, expected_file("win", "abcd0102"))
        self.assertRaises(Incomplete, check_disk, None, proof)
        absent = dict(exists=False, size=0, sha256="", other=0)
        check_disk(None, absent)
        self.assertRaises(Incomplete, check_disk, None, dict(absent, other=1))

    def test_peer_observations(self):
        message = dict(own=True, delivered=1)
        check_chat(message, dict(received=True), 0)
        self.assertRaises(Incomplete, check_chat, message, dict(received=False), 0)
        self.assertRaises(Incomplete, check_chat, message, dict(received=True), 1)
        offer = dict(file=True, withdraw=True)
        receiver = dict(file=True, accept=True, reject=True)
        check_offer(offer, receiver)
        for missing in receiver:
            self.assertRaises(Incomplete, check_offer, offer, {**receiver, missing: False})

    def test_settings_and_network_reset(self):
        marks = ["PRIVACY_BASELINE_OFF_VERIFIED", "GUEST_KEYBOARD_VERIFIED", "READY",
                 "NAT_DETACHED", "PRIVACY_BASELINE_RESTORED", "TEMPORARY_STATE_REMOVED", "ADMIN_END"]
        check_cleanup(marks)
        for i in range(len(marks)):
            self.assertRaises(Incomplete, check_cleanup, marks[:i] + marks[i + 1:])
        self.assertRaises(Incomplete, check_cleanup, list(reversed(marks)))
        self.assertRaises(Incomplete, check_cleanup, marks + ["Failure"])

    def test_partial_batches(self):
        def row(name, **fields):
            return dict(source="assisted", event=name, **fields)

        start = row("PREPARED", artifacts={"key": "digest"})
        end = row("REAPED", guest=True, operator=True, admin=0)
        label = next(plan()).label
        attempt = [row("BEGIN", label=label), row("reset", label=label, viewer=True, host=True)]
        self.assertRaises(Incomplete, review, [start, end], {})
        self.assertRaises(Incomplete, review, [start, end], start["artifacts"])
        # Starting a new invitation cannot supply a missing part of a failed attempt.
        with self.assertRaisesRegex(Incomplete, "unexpected start"):
            review([start, *attempt, *attempt, end], start["artifacts"])
        with self.assertRaisesRegex(Incomplete, "missing requested"):
            review([start, *attempt, row("CASE_FAILED", label=label), *attempt,
                    row("PASS", label=label), end], start["artifacts"])
        self.assertRaises(Incomplete, review_case, next(plan()), [row("frame"), row("frame")])

    def test_independent_blockers(self):
        pause = dict(before=(1, 1), file=(0, 0), both=(0, 0))
        for version, first in (("159", "renewed"), ("138", "withdrawn")):
            case = Exchange(version, "mac", "renew")
            good = dict(pause, resumed=(1, 1), **{first: (0, 0)})
            check_overlap(case, 1800, good)
            for key in good:
                with self.subTest(key=key, version=version):
                    self.assertRaises(Incomplete, check_overlap, case, 1800, {**good, key: (1, 0)})
            self.assertRaises(Incomplete, check_overlap, case, 1800, dict(pause, resumed=(1, 1)))
        case = Exchange("159", "win", "expire")
        good = dict(pause, late=(0, 0))
        check_overlap(case, 1800, good, expiry=300)
        self.assertRaises(Incomplete, check_overlap, case, 1800, pause, expiry=300)
        self.assertRaises(Incomplete, check_overlap, case, 1800, good, expiry=250)


if __name__ == "__main__":
    unittest.main()
