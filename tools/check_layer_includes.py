#!/usr/bin/env python3
"""Fail when a lower layer includes more upper-layer headers than allowed.

Each entry of LIMITS counts the #include lines in src/<from>/ that name a
header under src/<to>/ (for example "ui/app/window_ui_context.hpp").  These
are upward dependencies: rendering, file export and the headless core should
not depend on the UI.  The limits are today's counts and may only go down:

- more includes than the limit fail, and list every include of that pair;
- fewer includes also fail, asking to lower the limit, so the gain is kept.

Usage: tools/check_layer_includes.py [--root DIR]
"""

from __future__ import annotations

import argparse
import re
import sys
from collections import defaultdict
from pathlib import Path

# (from, to): allowed number of #include lines.  Only lower these.
LIMITS: dict[tuple[str, str], int] = {
    ("core", "ui"): 0,
    ("core", "io"): 1,
    ("data", "ui"): 0,
    ("math", "ui"): 0,
    ("anim", "ui"): 0,
    ("draw", "ui"): 0,
    ("draw", "render"): 0,
    ("draw", "io"): 0,
    ("draw", "doc"): 0,
    ("draw", "gpu"): 0,
    ("io", "ui"): 0,
    ("io", "doc"): 0,
    ("io", "render"): 0,
    ("render", "ui"): 0,
    ("render", "doc"): 0,
    ("render", "ipc"): 0,
    ("render", "daemon"): 0,
    ("render", "io"): 1,
    ("ipc", "ui"): 0,
    ("daemon", "ui"): 0,
    ("platform", "ui"): 2,
}

INCLUDE = re.compile(r'^\s*#\s*include\s*[<"](?:\.\./)*([A-Za-z0-9_]+)/[^">]*[">]')
SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl", ".mm"}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    args = parser.parse_args()
    root: Path = args.root

    found: dict[tuple[str, str], list[str]] = defaultdict(list)
    for layer in sorted({src for src, _ in LIMITS}):
        base = root / "src" / layer
        if not base.is_dir():
            print(f"src/{layer} does not exist: update LIMITS in {Path(__file__).name}")
            return 1
        for path in sorted(base.rglob("*")):
            if path.suffix not in SUFFIXES or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            text = path.read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(text.splitlines(), 1):
                m = INCLUDE.match(line)
                if m and (layer, m.group(1)) in LIMITS:
                    found[(layer, m.group(1))].append(f"{rel}:{lineno}: {line.strip()}")

    failed = False
    for (src, dst), limit in LIMITS.items():
        n = len(found[(src, dst)])
        if n > limit:
            failed = True
            print(f"src/{src} includes src/{dst} headers {n} times (limit {limit}):")
            for f in found[(src, dst)]:
                print("  " + f)
        elif n < limit:
            failed = True
            print(
                f"src/{src} includes src/{dst} headers {n} times, below the limit of {limit}: "
                f"lower LIMITS[('{src}', '{dst}')] to {n} in tools/check_layer_includes.py"
            )
    if failed:
        return 1
    print(f"Layer includes are within their limits ({len(LIMITS)} checked).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
