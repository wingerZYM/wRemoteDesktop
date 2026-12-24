"""RC closeout operations for the existing isolated Windows guest / Intel Mac drivers.

Sessions are never allowed to substitute for a launcher observation. Keep codes
in memory and emit only ordinal numbers and comparisons to the original process.
"""
from vm_mac_exchange import Exchange
from vm_mac_regression import require


def plan(version):
    require(version in ("138", "159"), "bad baseline")
    for host in ("win", "mac"):
        yield Exchange(version, host, "home")
        yield Exchange(version, host, "short")
        if host == "win":
            yield Exchange(version, host, "deliver")
            yield Exchange(version, host, "decline")
        else:
            yield Exchange(version, host, "receive")
    yield Exchange(version, "win", "expire")
    yield Exchange(version, "mac", "renew")
    yield Exchange(version, "mac", "expire")


def run_home(case, peers, profile, invalid, emit, *, sleep, session_host=None):
    require(case.mode == "home", "wrong test")
    if session_host is None:
        session_host = case.host == "win"
    host, viewer = peers[case.host], peers[case.viewer]
    codes = set()
    identities = {}

    def verified(side, action):
        result = side("home " + action)
        require(result.get("ok") is True and result["launcher"] == identities[side],
                "launcher changed or command failed")
        return result

    try:
        for side, role in ((viewer, "viewer"), (host, "host")):
            if session_host and role == "host":
                continue
            result = side(f"begin {case.version} {role} home {profile}")
            require(result["ready"] and result["launcher"] > 0, "launcher missing")
            identities[side] = result["launcher"]
        emit("launchers", host_home=not session_host)
        for i, action in enumerate(("reject", "allow", "allow")):
            if session_host:
                mode = "reject" if action == "reject" else "short"
                offer = host(f"begin {case.version} host {mode} {profile}")
            else:
                offer = host("home get")
                require(offer["launcher"] == identities[host], "host replaced")
            code = offer["invite"]
            require(code not in codes
                    and len(code) == 12 and code.isascii() and code.isdigit(), "invitation")
            codes.add(code)
            result = viewer("home enter " + code)
            require(result["launcher"] == identities[viewer], "viewer replaced")
            verified(viewer, "waiting")
            emit("waiting", turn=i)
            if session_host:
                require(host("grant")["ok"], "native confirmation")
            else:
                verified(host, action)
            if action == "reject":
                verified(viewer, "declined")
                emit("declined", turn=i)
            else:
                verified(viewer, "frame")
                emit("first_frame", turn=i)
                sleep(5)
                if session_host:
                    require(host("stop")["ok"], "native stop")
                else:
                    verified(host, "stop")
            verified(viewer, "idle")
            if session_host:
                require(not host("status")["live"] and host("reset")["clean"], "host exit")
            else:
                verified(host, "idle")
            require(invalid(code), "old code still valid")
            emit("idle", turn=i, status=404)
            if i == 1:
                for side, role in ((viewer, "viewer"), (host, "host")):
                    if session_host and role == "host":
                        continue
                    try:
                        diag = verified(side, "diag")
                    except RuntimeError as exc:
                        # Keep a failed preview separate from the ability to reconnect.
                        if not str(exc).startswith(("mac home ", "win home ")):
                            raise
                        emit("preview_incomplete", role=role)
                        continue
                    require(diag["redacted"] is True, "unsafe preview")
                    emit("preview", role=role, direct_udp=diag["direct_udp"])
        emit("reconnected", distinct_codes=len(codes), same_viewer=True, same_host=not session_host)
    finally:
        clean = []
        for side in (viewer, host):
            try:
                clean.append(side("reset")["clean"] is True)
            except Exception:
                clean.append(False)
        emit("reset", viewer=clean[0], host=clean[1])
        require(all(clean), "incomplete cleanup")


def resource_summary(rows):
    """Only compare samples of the same call. Report trends without a made-up leak threshold."""
    samples = [row for row in rows if row["event"] == "sample"]
    require(len(samples) >= 50, "missing resource samples")
    require(all(a["seconds"] < b["seconds"] for a, b in zip(samples, samples[1:])),
            "sample order")
    require(samples[-1]["seconds"] - samples[0]["seconds"] >= 1650, "resource interval")
    trend = {}
    for side, names in (("win", ("rssKiB", "privateKiB", "handles", "cpuMs")),
                        ("mac", ("rssKiB", "cpu", "processes"))):
        trend[side] = {}
        for name in names:
            values = [row["resources"][side][name] for row in samples]
            require(all(isinstance(v, (int, float)) and v >= 0 for v in values), "invalid sample")
            if name in ("rssKiB", "privateKiB", "handles", "processes"):
                require(min(values) > 0, "process missing")
            if name == "cpuMs":
                require(values == sorted(values), "process time regressed")
            trend[side][name] = dict(first=values[0], last=values[-1], peak=max(values))
    return trend
