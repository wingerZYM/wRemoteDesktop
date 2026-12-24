"""Produce an offline, per-archive readiness review. Never publishes a release."""
import argparse
from collections import Counter
import csv
import json
from pathlib import Path
import sys

from field_results import (arguments, check_fields, digest, nonempty, proof, read_json,
                           records, require)
import interop_coverage


def verify_archives(catalog, inputs, candidate, rollback):
    pins = catalog.plan["sha256"]
    require(digest(inputs / "NOTES.md") == pins["NOTES.md"], "release notes changed")
    manifests = []
    for folder, label in ((candidate, "candidate"), (rollback, "rollback")):
        path = folder / "BUILD_INFO.json"
        require(digest(path) == pins[label], f"{label} manifest changed")
        info = read_json(path)
        require(info["product"] == "wRemoteDesktop", "unexpected product")
        manifests.append(info)
    new, old = manifests
    require(new["version"] != old["version"], "rollback version equals candidate")
    for package, row in catalog.packages.items():
        base, platform = row["baseline"], row["platform"]
        suffix = ".zip" if platform.startswith("win-") else ".tar.gz"
        for info, folder, key, exe in (
                (new, candidate, "archive", "executable_sha256"),
                (old, rollback, "rollback", "rollback_executable_sha256")):
            build = info["builds"][base]
            filename = row[key]
            expected = f'wRD-{info["version"]}-{base}-{platform}{suffix}'
            require(filename == expected and build["baseline"] == base
                    and build["version"] == info["version"], "unexpected archive or baseline")
            matches = [entry for entry in build["artifacts"] if entry["name"] == filename]
            require(len(matches) == 1, "missing or duplicate manifest entry")
            artifact = matches[0]
            path = folder / filename
            require(path.is_file() and not path.is_symlink()
                    and path.stat().st_size == artifact["size"]
                    and artifact["executable_sha256"] == row[exe]
                    and digest(path) == artifact["sha256"] == catalog.hashes[filename],
                    f"archive or digest mismatch: {filename}")
        current = new["builds"][base]
        require(current["public_base"] == row["public_parent"] == old["builds"][base]["source_revision"]
                and current["candidate_commit"] == row["candidate_commit"]
                and current["source_tree"] == row["source_tree"]
                and int(row["size"]) == (candidate / package).stat().st_size,
                "candidate provenance mismatch")
    return new, old


def read_approvals(catalog, ledger, path):
    # A human must confirm authorization. Only explicitly supplied, scoped
    # decisions are considered, never a comment or a status in the field log.
    approvals = {}
    if path is None:
        return approvals
    for row in records(path):
        case, slot, package = row["case"], row["slot"], row["package"]
        key = case, slot, package
        require(key not in approvals and package in catalog.packages
                and any(c.slot == slot and package in c.targets for c in catalog.checks[case]),
                "duplicate or out-of-scope deferral")
        require(row["sha256"] == catalog.hashes[package]
                and nonempty(row, "approved_by", "reason", "resume"), "incomplete deferral")
        decision = read_json(proof(row, ledger / "evidence"))
        require(decision.get("decision") == "approved-deferral" and all(
            decision.get(k) == row[k] for k in ("case", "slot", "package", "sha256", "approved_by",
                                               "time", "reason", "resume")),
            "missing explicit approval for this case, slot and archive")
        approvals[key] = row["evidence"]
    return approvals


def review(catalog, approvals, new, old, isolated_calls=None):
    """Failures are sticky. A deferral can only cover an untested item."""
    packages = []
    for package, row in catalog.packages.items():
        statuses = {k: [] for k in ("blocked", "failed", "pending", "deferred", "passed")}
        for case, group in catalog.checks.items():
            for check in group:
                if package not in check.targets:
                    continue
                status = check.status
                item = dict(case=case, slot=check.slot, runs=[r["id"] for r in check.attempts])
                if any(r["source"] == "assisted" for r in check.attempts):
                    item["assisted"] = [r["id"] for r in check.attempts if r["source"] == "assisted"]
                if check.needs_reverse:
                    item["needs_reverse"] = True
                if "@" in (check.host, check.viewer):
                    item["shared"] = True
                if status in ("failed", "blocked"):
                    item["failures"] = [{key: r[key] for key in ("id", "result", "first_failure",
                                                                "next", "evidence")}
                                        for r in check.attempts if r["result"] != "passed"]
                approval = approvals.get((case, check.slot, package))
                if status == "pending" and approval:
                    status = "deferred"
                    item["approval"] = approval
                statuses[status].append(item)
        if statuses["blocked"] or statuses["failed"]:
            outcome = "需修复"
        elif statuses["pending"]:
            outcome = "待协测"
        else:
            outcome = "可提交发布评审"
        build = new["builds"][row["baseline"]]
        signature = {"win-x64": build["windows_signing"], "mac-x64": build["macos_signing"],
                     "mac-arm64": build["macos_signing"]}.get(row["platform"])
        packages.append(dict(**row, signing=signature, outcome=outcome, checks=statuses))
    interop = interop_coverage.interop(catalog, isolated_calls)
    outcomes = {row["outcome"] for row in packages}
    if "需修复" in outcomes:
        overall = "需修复"
    elif "待协测" in outcomes or not any(interop[source]["complete_groups"]
                                     for source in ("field", "assisted")):
        overall = "待协测"
    else:
        overall = "可提交发布评审"
    return dict(version=new["version"], prior=old["version"], packages=packages,
                overall=overall, interop=interop,
                assisted=catalog.assisted.get("jobs", []),
                assisted_sha256=catalog.plan["sha256"].get("assisted"),
                plan_sha256=catalog.plan_sha256,
                notes_sha256=catalog.plan["sha256"]["NOTES.md"])


def markdown(report):
    lines = [f'# {report["version"]} 客户端交付预审', '',
             f'**整批{report["overall"]}。** 下表仅汇总分包分项，互通覆盖单列。', '',
             f'协测计划 SHA-256 为 `{report["plan_sha256"]}`。', '',
             '仅供人工评审。未取得发布授权时保留上版。分项按适用包分别计数，跨包用例会出现在多行。',
             '标记“共用”的分项只证明该基线的指定组合。详见 review.json 的记录编号、失败步骤和复测条件。',
             '', '| 基线 | 平台 | 分项预审 | 阻断 | 失败 | 待测 | 已批准延期 | 通过 |',
             '| --- | --- | --- | --- | --- | --- | --- | --- |']
    for row in report["packages"]:
        counts = " | ".join(str(len(v)) for v in row["checks"].values())
        lines.append(f'| {row["baseline"]} | {row["platform"]} | {row["outcome"]} | {counts} |')
    if report["assisted"]:
        lines.extend(["", "## 授权双机功能验收", "",
                      f'双端证据 SHA-256 为 `{report["assisted_sha256"]}`。',
                      "保留 assisted 来源。文件、升级和设置结果只计相应功能，不能证明物理设备或跨平台操作。"])
        for job in report["assisted"]:
            lines.append(f'- {job["task"]} · {job["description"]}，通过 {job["count"]} 场（{job["run"]}）')
        refs = sorted({i["case"] for p in report["packages"] for i in p["checks"]["passed"]
                       if i.get("assisted") and i["slot"].startswith("win-x64-")})
        lines.append("- 双机覆盖的清单分项 " + ("、".join(refs) or "尚未覆盖完整分项"))
    lines.extend(interop_coverage.describe(report["interop"]))
    if report.get("focus"):
        lines.extend(["", "## Windows 客体共享给 Intel Mac 的输入恢复", "",
                      "以下为 assisted 功能证据。完整会话、真实声音和收件落盘等条件仍逐项核验。"])
        for item in report["focus"]:
            lines.append(f'- {item["case"]} · {item["description"]}通过，'
                         f'清理已复核，证据清单 `{item["evidence_sha256"]}`')
    if report.get("closeout"):
        data = report["closeout"]
        lines.extend(["", "## 授权客体与 Intel Mac 双向收尾", "",
                      f'证据清单 SHA-256 为 `{data["evidence_sha256"]}`。',
                      "只将自然到期的已核实观察归入 12、14 的 Intel 分项。"
                      "原有失败和阻断优先，其他平台、架构、声音与文件操作按实测记录。", "",
                      "| 基线及共享端 | 提醒间隔（秒） | 按钮等待（秒） | 自然到期（秒） |",
                      "| --- | ---: | ---: | ---: |"])
        for label, item in data["cases"].items():
            if label.endswith("-expire"):
                lines.append(f'| {label[:-7]} | {item["prompt"]} | {item["enabledAfter"]} | '
                             f'{item["expiry"]} |')
        lines.append("")
        for key, menu in data["menus"].items():
            titles = "可见" if menu["sessionTitle"] and menu["helpTitle"] else "缺失，需复核"
            lines.append(f'- Mac {key} 诊断预览已核验。会话与帮助菜单标题{titles}。')
    lines.extend(["", "## 升级和回退", "",
                  "升级前核对随附的双语说明和签名状态。Mac 原路径升级后复核录屏和辅助功能权限。",
                  f'发生阻断时停止共享，退出全部角色，核对同基线同架构的 {report["prior"]} 包摘要后原路径恢复，保留设置。',
                  "旧版无法执行新版剪贴板和文件限制。必须维持禁用时暂停连接。否则复核本机权限、取码、拒绝、允许、首帧和停止。"])
    for row in report["packages"]:
        lines.extend(["", f'## {row["baseline"]} · {row["platform"]}', "",
                      f'- 候选 `{row["archive"]}` · `{row["archive_sha256"]}`',
                      f'- 回退 `{row["rollback"]}` · `{row["rollback_sha256"]}`'])
        if row["signing"]:
            lines.append(f'- 签名 {row["signing"]}')
        for status, label in (("blocked", "阻断"), ("failed", "失败"),
                              ("pending", "待测"), ("deferred", "已批准延期")):
            if row["checks"][status]:
                refs = [f'{i["case"]}/{i["slot"]}' + ("（共用）" if i.get("shared") else "")
                        for i in row["checks"][status]]
                lines.append(f'- {label} ' + "、".join(refs))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    arguments(parser)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--rollback", type=Path, required=True)
    parser.add_argument("--focus", nargs=2, action="append", metavar=("BATCH", "SHA256"),
                        help="Assisted Windows-to-Intel Mac batch and pinned evidence manifest digest")
    parser.add_argument("--approvals", type=Path, help="Separate ledger of explicit human approvals")
    args = parser.parse_args()
    try:
        catalog = check_fields(args.inputs, args.ledger, closeout=args.closeout)
        manifests = verify_archives(catalog, args.inputs, args.candidate, args.rollback)
        approvals = read_approvals(catalog, args.ledger, args.approvals)
        calls = args.inputs / "calls"
        report = review(catalog, approvals, *manifests, isolated_calls=calls if calls.exists() else None)
        if args.closeout:
            report["closeout"] = catalog.assisted["closeout"]
        if args.focus:
            from vm_mac_focus import read_batch
            items = [i for path, pin in args.focus
                     for i in read_batch(Path(path), pin, report["packages"])]
            require(len(items) == len({i["label"] for i in items}), "duplicate focus batch")
            report["focus"] = items
        args.output.mkdir()
        (args.output / "NOTES.md").write_bytes((args.inputs / "NOTES.md").read_bytes())
        (args.output / "review.json").write_text(json.dumps(report, ensure_ascii=False, indent=2)
                                                 + "\n", encoding="utf-8")
        (args.output / "REVIEW.md").write_text(markdown(report), encoding="utf-8")
        # Keep stdout compatible with the frozen per-package acceptance script.
        print(f'整批{report["overall"]}。分包统计与互通范围详见 REVIEW.md。', file=sys.stderr)
        print(json.dumps(Counter(r["outcome"] for r in report["packages"]), ensure_ascii=False))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, csv.Error) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
