"""Review directional interop evidence without pooling test sources or servers."""
from collections import defaultdict
from itertools import product

from field_results import name, records, require, signaling_group
from session_report import summary


def isolated_calls(catalog, folder):
    """Read the frozen one-way Linux calls. Filenames never determine roles."""
    if folder is None:
        return
    require(folder.is_dir() and not folder.is_symlink(), "invalid isolated calls directory")
    binaries = {}
    for package, row in catalog.packages.items():
        if row["platform"] == "linux-x64":
            for archive in (package, row["rollback"]):
                sha = catalog.executables[archive]
                require(sha not in binaries, "ambiguous isolated executable")
                binaries[sha] = archive
    for path in sorted(folder.glob("*.jsonl")):
        require(name(path.name) and path.is_file() and not path.is_symlink(),
                "invalid isolated evidence filename")
        events = list(records(path))
        require([e.get("event") for e in events] == ["start", "passed", "complete"],
                f"incomplete isolated call: {path.name}")
        start, passed, _ = events
        pair = start.get("binaries")
        require(isinstance(pair, list) and len(pair) == 2 and all(h in binaries for h in pair),
                f"unknown isolated executable: {path.name}")
        group = signaling_group(start)
        require(all(e.get("source", "isolated") == "isolated"
                    and e.get("signaling_group", group) == group for e in events)
                and all(type(start.get(k)) is int and start[k] == 1 for k in ("rounds", "directions"))
                and not start.get("modes") and type(start.get("messages")) is int and start["messages"] > 0
                and all(type(passed.get(k)) is int for k in ("host_index", "round", "messages"))
                and type(passed.get("frames")) is int and passed["frames"] > 0
                and summary(events)["complete"], f"invalid isolated call: {path.name}")
        yield dict(id=path.name, host=binaries[pair[0]], viewer=binaries[pair[1]],
                   signaling_group=group)


def coverage(calls, labels, required):
    groups = defaultdict(set)
    unknown, observed, evidence = [], set(), []
    for call in calls:
        direction = f'{labels[call["host"]]} → {labels[call["viewer"]]}'
        evidence.append(dict(call, direction=direction))
        observed.add(direction)
        group = call["signaling_group"]
        if group is None:
            unknown.append(call["id"])
        else:
            groups[group].add(direction)
    # Unknown instances can establish a direction, never a common group.
    return dict(calls=evidence, unknown_group=unknown, observed=sorted(observed),
                unseen=sorted(required - observed),
                missing_by_group={group: sorted(required - pairs)
                                  for group, pairs in sorted(groups.items())},
                complete_groups=sorted(group for group, pairs in groups.items() if required <= pairs))


def interop(catalog, folder=None):
    labels = {}
    for package, row in catalog.packages.items():
        labels[package] = row["baseline"]
        labels[row["rollback"]] = "旧" + row["baseline"]
    bases = catalog.plan["baselines"]
    required = {f"{host} → {viewer}" for host, viewer in product(bases, repeat=2)}
    for base in bases:
        required.update((f"{base} → 旧{base}", f"旧{base} → {base}"))
    isolated = coverage(isolated_calls(catalog, folder), labels, required)
    field = coverage(catalog.calls, labels, required)
    field["unverified"] = catalog.unverified
    assisted = coverage(getattr(catalog, "assisted", {}).get("calls", []), labels, required)
    return dict(required=sorted(required), isolated=isolated, field=field, assisted=assisted)


def describe(report):
    lines = ["", "## 互通覆盖", "",
             "按 Host → Viewer 列出，旧指上一公开版。每个信令组单独核对，未知组只列方向。",
             "实测与授权双机各自核对完整信令组，禁止跨来源拼接。R2 隔离记录仅供参考。"]
    for key, title in (("isolated", "R2 隔离"), ("field", "R3 实测"),
                       ("assisted", "授权双机功能验收")):
        data = report[key]
        lines.extend(["", f"### {title}", "",
                      f'- 已核对 {len(data["calls"])} 次，信令组未知 {len(data["unknown_group"])} 次。',
                      "- 已见方向 " + ("、".join(data["observed"]) or "无")])
        if data.get("unverified"):
            lines.append(f'- 另有 {len(data["unverified"])} 次缺少程序摘要或首帧证据，未计入。')
        if not data["missing_by_group"]:
            lines.append("- 未确认共同信令组。")
            if data["unseen"]:
                lines.append("- 未见方向 " + "、".join(data["unseen"]))
        for group, missing in data["missing_by_group"].items():
            detail = "缺 " + "、".join(missing) if missing else "方向齐全"
            lines.append(f"- {group} 组{detail}")
    return lines
