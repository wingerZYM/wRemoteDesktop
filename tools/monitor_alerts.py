"""Per-component public monitor state and notification delivery."""
from contextlib import contextmanager
import fcntl
import http.client
import ipaddress
import json
import os
from pathlib import Path
import sys
from tempfile import NamedTemporaryFile
from urllib.error import URLError
from urllib.parse import urlsplit
from urllib.request import build_opener, HTTPRedirectHandler, Request
import uuid


@contextmanager
def monitor_state(path):
    if path is None:
        yield
        return
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with path.with_name(path.name + ".lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def save(path, data):
    with NamedTemporaryFile(dir=path.parent, mode="w", delete=False) as f:
        tmp = Path(f.name)
        try:
            json.dump(data, f)
            f.flush()
            os.fsync(f.fileno())
            os.replace(tmp, path)
        finally:
            tmp.unlink(missing_ok=True)


def transition(key, observation, state, now, *, immediate=False):
    status = observation["status"]
    if status == "unknown":
        state["failures"] = 0
        return None
    active = state.get("active")
    if status == "ok":
        state.clear()
        return "recovered" if active else None
    is_cert = key.endswith("_cert")
    state["failures"] = min(2, state.get("failures", 0) + 1)
    if not immediate and not is_cert and state["failures"] < 2:
        return None
    if active != status:
        event = "alert" if not active else "severity_changed"
    elif is_cert and now - state["notified_at"] >= 86400:
        event = "reminder"
    else:
        return None
    state.update(active=status, notified_at=now)
    return event


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def deliver(event, url):
    body = json.dumps(event, ensure_ascii=False)
    if not url:
        print(body, file=sys.stderr, flush=True)
        return
    endpoint = urlsplit(url)
    if endpoint.scheme != "https":
        try:
            local = ipaddress.ip_address(endpoint.hostname).is_loopback
        except ValueError:
            local = False
        if endpoint.scheme != "http" or not local:
            raise ValueError("webhook requires HTTPS or a loopback HTTP receiver")
    request = Request(url, data=body.encode(), headers={
        "Content-Type": "application/json", "Idempotency-Key": event["event_id"]})
    try:
        with build_opener(NoRedirect()).open(request, timeout=5) as response:
            if not 200 <= response.status < 300:
                raise OSError("webhook did not acknowledge event")
    except (URLError, OSError, ValueError, http.client.HTTPException):
        raise RuntimeError("webhook delivery failed; event queued for retry") from None


def notify(path, report, url, *, immediate=(), checkpoint=None, send=deliver):
    target = report.get("target") or [report["host"], report["port"], report["turn_port"]]
    state = json.loads(path.read_text()) if path.exists() else {
        "target": target, "components": {}, "pending": []}
    if state["target"] != target:
        raise ValueError("use a separate state file for each monitoring target")
    now = report["sample_time"]
    for key, observation in report["checks"].items():
        component = state["components"].setdefault(key, {})
        event = transition(key, observation, component, now, immediate=key in immediate)
        if event:
            state["pending"].append({"target": target, "component": key, "event": event,
                                     "event_id": uuid.uuid4().hex, "time": now, **observation})
    if checkpoint is not None:
        # Commit the input position and queued events together before delivery.
        state["checkpoint"] = checkpoint
    save(path, state)
    while state["pending"]:
        send(state["pending"][0], url)
        del state["pending"][0]
        save(path, state)
