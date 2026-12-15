"""Check the real Linux Host encoder factory and its decoded desktop frames."""
import argparse
from pathlib import Path
import re
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("test_binary", type=Path)
    for codec in ("av1", "h264"):
        parser.add_argument(f"--{codec}", required=True,
                            choices=("software", "hardware", "vea", "native"))
    args = parser.parse_args()
    run = subprocess.run([args.test_binary.resolve(), "--continuous"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True, timeout=120)
    print(run.stdout, end="", flush=True)
    run.check_returncode()
    for codec, expected, software, factory in [
        ("AV1", args.av1, "libaom", "vaav1(lp)?enc"),
        ("H264", args.h264, "OpenH264", "vah264(lp)?enc"),
    ]:
        backend = software if expected == "software" else "hardware"
        actual = re.findall(rf"^VIDEO_ENCODER codec={codec} backend=(\w+)$", run.stdout, re.M)
        if actual != [backend] or f"PASS {codec} 90 decoded frames" not in run.stdout:
            raise ValueError(f"{codec} expected {backend} and 90 verified frames, observed {actual}")
        if backend == "hardware":
            paths = re.findall(rf"^VIDEO_ENCODER_PATH codec={codec} path=(vea|native)$",
                               run.stdout, re.M)
            if len(paths) != 1 or expected not in ("hardware", paths[0]):
                raise ValueError(f"{codec} expected {expected}, observed paths {paths}")
            if paths[0] == "native" and not re.search(
                    rf"^VIDEO_VAAPI encoder={factory} rate-control=\w+$", run.stdout, re.M):
                raise ValueError(f"Missing GStreamer VA-API encoder evidence for {codec}")
        if expected == "software" and f"VIDEO_ENCODER_FALLBACK codec={codec} " not in run.stdout:
            raise ValueError(f"Missing software fallback evidence for {codec}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
