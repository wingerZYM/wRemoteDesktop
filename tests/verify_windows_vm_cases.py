"""Review two sanitized reports for one fixed Windows VM job."""
import argparse
import json
from pathlib import Path
import sys

from windows_vm_cases import TASKS, read_rows, review_pair


def verify(task, host_path, viewer_path, *, input_regression=False):
    host, viewer = read_rows(host_path), read_rows(viewer_path)
    issues = review_pair(task, host, viewer, input_regression=input_regression)
    results = []
    for case, missing in zip(TASKS[task], issues, strict=True):
        results.append(dict(phase=case.phase, action=case.action, host=case.client("host"),
                            viewer=case.client("viewer"), missing=missing))
    return dict(source="assisted", task=task, passed=not any(issues), cases=results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--task", choices=TASKS, required=True)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--input-regression", action="store_true",
                        help="Require the extended wheel and recovery checks in U, V, E or I")
    args = parser.parse_args()
    if args.input_regression and args.task not in ("U", "V", "E", "I"):
        parser.error("--input-regression requires task U, V, E or I")
    try:
        summary = verify(args.task, args.host, args.viewer, input_regression=args.input_regression)
    except (OSError, ValueError, TypeError, KeyError, RecursionError):
        parser.error("Invalid or incomplete report pair")
    print(json.dumps(summary, indent=2))
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
