"""Use wRD's consent icon and sharing bar in every Windows resource locale."""

from pathlib import Path
import re
import sys


def main():
    source, sharing, output = map(Path, sys.argv[1:])
    rc = source.read_text(encoding="utf-16")
    # core.rc repeats both resources per language. A localized upstream dialog
    # would take precedence over our language-neutral resource at runtime.
    icon = r'^IDI_CHROME_REMOTE_DESKTOP[ \t]+ICON[ \t]+"[^"]+"[ \t]*$'
    dialog = r"^IDD_DISCONNECT DIALOGEX\b.*?^END[ \t]*$"
    rc, icons = re.subn(icon, "", rc, flags=re.MULTILINE)
    rc, dialogs = re.subn(dialog, "", rc, flags=re.MULTILINE | re.DOTALL)
    if not icons or dialogs != icons or re.search(r"^IDD_DISCONNECT\b", rc, re.M):
        raise ValueError("Unexpected upstream Host icon or disconnect dialog resources")
    output.write_text(rc + "\n" + sharing.read_text(encoding="utf-8"), encoding="utf-16")


if __name__ == "__main__":
    main()
