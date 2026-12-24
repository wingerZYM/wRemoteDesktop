"""Run Chromium GTests without a real desktop. Each run writes a new report."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "tools"))
import build_cache

RELEASE = "release_acceptance_test"
FILES = ("success", "empty", "reject", "cancel-send", "cancel-receive", "disconnect", "collision")
CHAT = ("chat", "chat-legacy")


def require(value, reason):
    if not value:
        raise ValueError(reason)


def results(xml, expected=None):
    root = ET.parse(xml).getroot()
    require(root.tag == "testsuites" and int(root.get("errors", "-1")) == 0
            and int(root.get("disabled", "-1")) == 0, "invalid, disabled or errored tests")
    cases = {}
    for node in root.findall("./testsuite/testcase"):
        name = node.get("classname") + "." + node.get("name")
        require(name not in cases and node.get("status") == "run", "duplicate or disabled test")
        prop = node.find('./properties/property[@name="verdict"]')
        verdict = prop.get("value") if prop is not None else None
        if node.find("failure") is not None or node.find("error") is not None:
            state = "blocked" if verdict == "blocked" else "failed"
        elif node.find("skipped") is not None or node.get("result") == "skipped":
            state = "deferred" if verdict == "deferred" else "pending"
        else:
            require(node.get("result") == "completed", "incomplete test")
            state = "passed"
        require(not verdict or verdict == state, f"contradictory result for {name}")
        cases[name] = state
    require(cases and len(cases) == int(root.get("tests", "-1")), "empty or incomplete GTest XML")
    require(sum(s in ("failed", "blocked") for s in cases.values()) ==
            int(root.get("failures", "-1")), "inconsistent failure count")
    if expected is not None:
        actual = {n for n in cases if n.startswith(
            ("ReleaseSlot.", "ReleaseInterop.", "ReleaseNetwork."))}
        require(actual == expected, "incomplete release coverage")
    return cases


def invoke(binary, label, flags, args, *, ui=False, data=None, expected=None):
    started = time.monotonic()
    xml = args.output / (label + ".xml")
    log = args.output / (label + ".log")
    command = [str(binary), "--gtest_output=xml:" + str(xml), "--gtest_color=no", *flags]
    if args.shuffle:
        command.append("--gtest_shuffle")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("GTEST_", "WRD_TEST_"))}
    report = dict(binary=label)
    try:
        with tempfile.TemporaryDirectory() as home, log.open("xb") as stream:
            if sys.platform.startswith("linux"):
                env.update(HOME=home, XDG_CONFIG_HOME=home, XDG_RUNTIME_DIR=home,
                           XDG_CACHE_HOME=home, XDG_DATA_HOME=home, GSETTINGS_BACKEND="memory",
                           NO_AT_BRIDGE="1")
                for key in ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "XAUTHORITY"):
                    env.pop(key, None)
            if ui:
                env.update(GDK_BACKEND="x11", LIBGL_ALWAYS_SOFTWARE="1")
                command = ["xvfb-run", "-a", "-s", "-screen 0 1920x1080x24 -nolisten tcp -noreset",
                           "dbus-run-session", "--", *command]
            with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=stream,
                                  stderr=subprocess.STDOUT, cwd=home, env=env,
                                  start_new_session=os.name == "posix") as child:
                try:
                    child.communicate(data, timeout=args.timeout)
                except BaseException:
                    if os.name == "posix":
                        try:
                            os.killpg(child.pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    else:
                        child.kill()
                    child.wait()
                    raise
                report["code"] = child.returncode
            report["cases"] = results(xml, expected)
            failures = any(s in ("blocked", "failed") for s in report["cases"].values())
            require(child.returncode == int(failures), f"unexpected process exit {child.returncode}")
    except (ValueError, TypeError, OSError, ET.ParseError, subprocess.TimeoutExpired) as exc:
        report["error"] = str(exc)
    report["elapsed_ms"] = round((time.monotonic() - started) * 1000)
    return report


def peers(args, binary, other):
    reports = []
    with ThreadPoolExecutor(max_workers=2) as pool:
        for case in (*FILES, *CHAT):
            for sender in (0, 1):
                with tempfile.TemporaryDirectory() as wire:
                    jobs = []
                    for index, path in enumerate((binary, other)):
                        name = f"upload_peer_test-{case}-sender{sender}-peer{index}"
                        flags = ["--wire=" + wire, "--case=" + case]
                        if sender == index:
                            flags.append("--send")
                        jobs.append(pool.submit(invoke, path, name, flags, args))
                    reports.extend(job.result() for job in jobs)
    return reports


def summarize(reports):
    counts = Counter(s for report in reports for s in report.get("cases", {}).values())
    errors = sum("error" in r for r in reports)
    if errors or not counts or counts["failed"] or counts["blocked"]:
        code = 1
    elif counts["pending"] or counts["deferred"]:
        code = 2
    else:
        code = 0
    groups = {}
    for report in reports:
        for name, state in report.get("cases", {}).items():
            suite = name.partition(".")[0]
            groups.setdefault(suite, Counter())[state] += 1
    return dict(code=code, counts=dict(counts), errors=errors, groups=groups, runs=reports)


def run(args):
    with ExitStack() as locks:
        for root in build_cache.cache_users(args.bin, args.peer_bin):
            require(not build_cache.overlaps(root, args.output.resolve()),
                    "store reports outside build caches")
            locks.enter_context(build_cache.lock(root))
        return run_locked(args)


def run_locked(args):
    inventory = json.loads((HERE / "gtest_suites.json").read_text())
    platform = {"linux": "linux", "darwin": "mac", "win32": "win"}[sys.platform]
    require(args.jobs >= 1 and args.timeout > 0, "invalid jobs or timeout")
    suites = set(args.suite or ["quick"])
    require("ui" not in suites or platform == "linux", "ui needs isolated Linux Xvfb")
    require("release" in suites or not any((args.inputs, args.ledger, args.candidate,
            args.rollback, args.closeout, args.review, args.approvals)), "select --suite release")
    require(bool(args.receipt) == ("playback" in suites) and not {"playback", "release"} <= suites,
            "use --receipt with --suite playback separately from release")
    require("peers" in suites or not args.peer_bin, "--peer-bin needs --suite peers")
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    suffix = ".exe" if platform == "win" else ""
    targets = []
    if "quick" in suites:
        targets.extend(inventory["common"] + inventory[platform])
    if "ui" in suites:
        targets.extend(inventory["linux_ui"])
    if suites & {"release", "playback"} and RELEASE not in targets:
        targets.append(RELEASE)
    require(len(set(targets)) == len(targets), "duplicate test target")
    payload = expected = evidence = None
    if "release" in suites:
        import gtest_evidence
        data, evidence = gtest_evidence.load(args)
        payload = data.encode()
        expected = {"ReleaseSlot." + k for k in evidence["slots"]}
        expected.add("ReleaseInterop.EightDirectionsInOneGroup")
        expected |= {"ReleaseNetwork." + k for k in evidence.get("network", [])}
    elif "playback" in suites:
        import playback_evidence
        data, evidence = playback_evidence.load(args.receipt)
        payload = data.encode()
        expected = {"ReleaseNetwork." + k for k in evidence["network"]}

    def launch(name):
        exe = (args.bin / (name + suffix)).resolve()
        if name == RELEASE and payload:
            flag = "--network" if "playback" in suites else "--evidence"
            return invoke(exe, name, [flag], args, data=payload, expected=expected)
        return invoke(exe, name, [], args, ui=name in inventory["linux_ui"])

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        reports = list(pool.map(launch, targets))
    if "peers" in suites:
        name = "upload_peer_test" + suffix
        reports.extend(peers(args, (args.bin / name).resolve(),
                             ((args.peer_bin or args.bin) / name).resolve()))
    summary = summarize(reports)
    if evidence:
        summary["evidence"] = evidence
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", action="append", choices=("quick", "ui", "peers", "release", "playback"))
    parser.add_argument("--receipt", nargs=2, action="append", metavar=("FILE", "SHA256"))
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="New directory only")
    parser.add_argument("--peer-bin", type=Path)
    parser.add_argument("--shuffle", action="store_true")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--timeout", type=int, default=45, help="Per-process seconds")
    for option in ("inputs", "ledger", "candidate", "rollback", "approvals"):
        parser.add_argument("--" + option, type=Path)
    parser.add_argument("--closeout", nargs=2, metavar=("BATCH", "SHA256"))
    parser.add_argument("--review", nargs=2, metavar=("REVIEW_JSON", "SHA256"))
    args = parser.parse_args()
    started = time.monotonic()
    try:
        summary = run(args)
    except (ValueError, KeyError, IndexError, TypeError, AssertionError, OSError, RuntimeError) as exc:
        print(f"GTest preflight failed: {exc}", file=sys.stderr)
        return 1
    summary["elapsed_ms"] = round((time.monotonic() - started) * 1000)
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps({k: summary[k] for k in ("code", "counts", "errors", "elapsed_ms")}))
    for group, counts in sorted(summary["groups"].items()):
        if group.startswith("Release"):
            print(group, dict(counts))
    for row in summary["runs"]:
        if "error" in row:
            print(row["binary"], row["error"])
        for name, status in row.get("cases", {}).items():
            if status in ("blocked", "failed"):
                print(row["binary"], status, name)
    return summary["code"]


if __name__ == "__main__":
    sys.exit(main())
