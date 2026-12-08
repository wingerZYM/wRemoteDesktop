"""Build the desktop session's ICU resource and its exact decoded size."""

from pathlib import Path
import subprocess
import sys


def main():
    encoder, source, packed, header = map(Path, sys.argv[1:])
    subprocess.run([encoder.resolve(), "-q", "11", "-w", "24", "-f", "-n",
                    "-o", packed, source], check=True)
    header.write_text(
        "#pragma once\n#include <stddef.h>\n"
        f"inline constexpr size_t kWrdIcuDataSize = {source.stat().st_size};\n",
        encoding="ascii")


if __name__ == "__main__":
    main()
