#!/usr/bin/env python3
"""Fail when core Spectra includes code of an add-on.

PX4 (src/adapters/px4/) and ROS 2 (src/adapters/ros2/) are add-ons: they plug
into core through its extension points (src/ui/workspace/native_plugin.hpp,
src/ui/logs/log_file_view.hpp), and core never includes their headers.  The
programs that link an add-on as a built-in plugin say so at their #include
(see ALLOWED below).

Usage: tools/check_core_addon_free.py [--root DIR]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ADDON_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"](adapters/(px4|ros2)/[^">]*)[">]')

# Core: everything under these folders except the add-ons' own.
CORE_DIRS = ["src", "include"]
ADDON_DIRS = ["src/adapters/px4", "src/adapters/ros2"]

# Programs that register an add-on as a built-in plugin.
ALLOWED = {
    "src/app/main.cpp": {"adapters/px4/px4_plugin.hpp"},
    "src/agent/main.cpp": {"adapters/px4/px4_plugin.hpp"},
}

SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl"}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    args = parser.parse_args()
    root: Path = args.root

    findings: list[str] = []
    for core in CORE_DIRS:
        for path in sorted((root / core).rglob("*")):
            if path.suffix not in SUFFIXES or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            if any(rel == d or rel.startswith(d + "/") for d in ADDON_DIRS):
                continue
            allowed = ALLOWED.get(rel, set())
            text = path.read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(text.splitlines(), 1):
                m = ADDON_INCLUDE.match(line)
                if m and m.group(1) not in allowed:
                    findings.append(f"{rel}:{lineno}: includes {m.group(1)}")

    if findings:
        print("Core Spectra must not include add-on code (use an extension point):")
        for f in findings:
            print("  " + f)
        return 1
    print("Core Spectra includes no add-on code.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
