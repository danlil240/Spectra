#!/usr/bin/env python3
"""Fail when a Series subclass is missing from the save code or its tests.

Every class in include/spectra/ that derives from Series must be written by
the .spectra serializer (src/ui/workspace/figure_serializer.cpp).  savefig(),
the Export dialog and windowed PNG export draw a copy made through it, so a
type it skips is lost from saved files and from exported images.

The class must also be named in the tests that build one series of every type:
CopyKeepsEverySeriesType (tests/unit/test_figure_serializer.cpp) and
SeriesTypesNotSentAreKnown (tests/unit/test_multiproc_snapshot.cpp).

Usage: tools/check_series_coverage.py [--root DIR]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SERIES_CLASS = re.compile(r"^\s*class\s+(\w+)\s*(?:final\s*)?:\s*public\s+(?:spectra::)?Series\b", re.M)

SERIALIZER = "src/ui/workspace/figure_serializer.cpp"
TESTS = [
    "tests/unit/test_figure_serializer.cpp",
    "tests/unit/test_multiproc_snapshot.cpp",
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    args = parser.parse_args()
    root: Path = args.root

    classes: list[tuple[str, str]] = []
    for header in sorted((root / "include/spectra").glob("*.hpp")):
        for m in SERIES_CLASS.finditer(header.read_text(encoding="utf-8", errors="replace")):
            classes.append((m.group(1), header.relative_to(root).as_posix()))
    if not classes:
        print("No Series subclasses found: is --root the repository?")
        return 1

    serializer = (root / SERIALIZER).read_text(encoding="utf-8", errors="replace")
    tests = {t: (root / t).read_text(encoding="utf-8", errors="replace") for t in TESTS}

    findings: list[str] = []
    for name, header in classes:
        if not re.search(rf"dynamic_cast<\s*(?:const\s+)?{name}\s*\*\s*>", serializer):
            findings.append(f"{header}: {name} is not saved by {SERIALIZER}")
        for test, text in tests.items():
            if not re.search(rf"\b{name}\b", text):
                findings.append(f"{header}: {name} is not named in {test}")

    if findings:
        print("Every Series subclass must be saved and covered by the round-trip tests:")
        for f in findings:
            print("  " + f)
        return 1
    print(f"All {len(classes)} Series subclasses are saved and tested.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
