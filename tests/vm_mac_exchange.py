"""Acceptance checks for a Windows guest paired with a foreground Mac.

The desktop adapters keep invitations and clipboard contents local. Evidence
contains only counters, fixed labels, and digests of generated test files.
"""
from dataclasses import dataclass
import hashlib
import re

from vm_mac_regression import check_timing, require


@dataclass(frozen=True)
class Exchange:
    version: str
    host: str
    mode: str

    @property
    def label(self):
        return "-".join((self.version, self.host, self.mode))

    @property
    def viewer(self):
        return "mac" if self.host == "win" else "win"

    @property
    def timer(self):
        return self.mode in ("renew", "expire")


def plan():
    for version in ("159", "138"):
        # File directions are independent of which machine shares its screen.
        yield Exchange(version, "win", "deliver")
        yield Exchange(version, "win", "decline")
        yield Exchange(version, "mac", "receive")
        for mode in ("renew", "expire"):
            for host in ("win", "mac"):
                yield Exchange(version, host, mode)


def expected_file(sender, tag):
    require(sender in ("win", "mac") and re.fullmatch("[0-9a-f]{8}", tag), "file identity")
    seed = ("wrd-test-" + sender + tag).encode("ascii")
    data = hashlib.shake_256(seed).digest(731033)
    return dict(exists=True, size=len(data), sha256=hashlib.sha256(data).hexdigest(), other=0)


def check_disk(expected, actual):
    """Include unexpected names and temporary files, even in the negative cases."""
    absent = dict(exists=False, size=0, sha256="", other=0)
    require(actual == (expected if expected is not None else absent), "destination mismatch")


def check_offer(sender, receiver):
    require(sender["file"] and sender["withdraw"], "outgoing request missing")
    require(receiver["file"] and receiver["accept"] and receiver["reject"],
            "incoming confirmation missing")


def check_chat(sender, receiver, before):
    require(sender["own"] and sender["delivered"] > before, "missing delivery receipt")
    require(receiver["received"], "missing peer message")


def check_overlap(case, prompt, probes, *, expiry=None):
    """Require an independent pause after clearing just one of the two blockers."""
    require(case.timer and probes.get("before") == (1, 1), "baseline input")
    require(probes.get("file") == (0, 0), "input during file request")
    if case.mode == "renew":
        first = "renewed" if case.version == "159" else "withdrawn"
        require(probes.get(first) == (0, 0), "single remaining pause")
    else:
        require(probes.get("late") == (0, 0), "input before expiry")
    check_timing(case.mode, prompt, probes.get("both"), expiry=expiry,
                 resumed=probes.get("resumed"))
