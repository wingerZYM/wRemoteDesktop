"""Generate compressed, offline notices from this build's actual dependencies."""
from html.parser import HTMLParser
from pathlib import Path
import platform
import sys
import tempfile
import zlib

src, build, output, depfile = map(lambda p: Path(p).resolve(), sys.argv[1:])
sys.path.insert(0, str(src / "remote_desktop/tools"))
from binary_notices import NOTICE_FILES, write_notices


class PlainText(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.parts = []
        self.hidden = 0
        self.links = []

    def handle_starttag(self, tag, attrs):
        if tag in ("script", "style"):
            self.hidden += 1
        if tag in ("p", "div", "pre", "h1", "h2", "h3", "li", "br"):
            self.parts.append("\n")
        if tag == "a":
            self.links.append(dict(attrs).get("href", ""))

    def handle_endtag(self, tag):
        if tag in ("script", "style"):
            self.hidden -= 1
        if tag in ("p", "div", "pre", "h1", "h2", "h3", "li"):
            self.parts.append("\n")
        if tag == "a" and self.links:
            link = self.links.pop()
            if link.startswith(("https://", "http://")):
                self.parts.append(" (" + link + ")")

    def handle_data(self, data):
        if not self.hidden:
            self.parts.append(data)


host = {"Linux": "linux64", "Darwin": "mac", "Windows": "win"}[platform.system()]
suffix = ".exe" if host == "win" else ""
gn = src / "buildtools" / host / ("gn" + suffix)
ninja = src / "third_party/ninja" / ("ninja" + suffix)
with tempfile.TemporaryDirectory(dir=output.parent, prefix="notices-") as temporary:
    dest = Path(temporary)
    deps = write_notices(src, build, dest, str(gn), str(ninja), ["wRDHost", "wRDViewer"])
    documents = [(dest / name).read_bytes() for name in NOTICE_FILES]
parser = PlainText()
parser.feed(documents[2].decode("utf-8"))
documents.append("".join(parser.parts).encode())
lines = ['#include "remote_desktop/app/support/notices.h"',
         '#include "third_party/zlib/zlib.h"',
         'namespace remote_desktop::support {', 'namespace {']
for i, raw in enumerate(documents):
    packed = zlib.compress(raw, 9)
    lines.append(f'const unsigned char kNotice{i}[] = {{')
    lines.extend(','.join(map(str, packed[n:n+32])) + ',' for n in range(0, len(packed), 32))
    lines.append('};')
lines += ['}  // namespace', 'std::string Notice(int index) {', '  switch (index) {']
for i, raw in enumerate(documents):
    lines += [f'    case {i}: {{', f'      std::string text({len(raw)}, char(0));',
              '      uLongf length = text.size();',
              f'      if (uncompress(reinterpret_cast<Bytef*>(text.data()), &length, kNotice{i}, sizeof(kNotice{i})) != Z_OK || length != text.size()) return {{}};',
              '      return text;', '    }']
lines += ['    default: return {};', '  }', '}', '}  // namespace']
generated = '\n'.join(lines) + '\n'
if not output.exists() or output.read_text() != generated:
    output.write_text(generated)
# Metadata / license edits also rebuild the embedded data. The Ninja manifest
# input catches dependency graph changes, including newly linked components.
deps.add(src / "tools/licenses/licenses.py")
deps.add(build / "build.ninja")
def escape(path):
    return str(path).replace('$', '$$').replace(' ', '$ ').replace(':', '$:')
depfile.write_text(escape(output) + ': ' + ' '.join(escape(p) for p in sorted(deps)) + '\n')
