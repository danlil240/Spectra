#!/usr/bin/env python3
"""Fail when a Series subclass is missing from the save code or its tests.

Every class in include/spectra/ that derives from Series must have its
samples written by src/doc/series_data.cpp (encode_samples), which .spectra
files use.  savefig(), the Export dialog and windowed PNG export draw a copy
made through those files, so a type it skips is lost from saved files and
from exported images.

It must have a document-state table in the SeriesKind union of
src/doc/schema/doc_state.fbs (cpp_type: the class), which the generated
SPECTRA_DOC_SERIES_KIND list in src/doc/generated/doc_state_props.hpp names;
the document mapping and its round-trip tests go through that list.

The class must also be named in the tests that build one series of every type:
CopyKeepsEverySeriesType (tests/unit/test_figure_serializer.cpp),
SeriesTypesNotSentAreKnown (tests/unit/test_multiproc_snapshot.cpp) and
DuplicateKeepsEverySeriesType (tests/unit/test_figure_manager.cpp).

Usage: tools/check_series_coverage.py [--root DIR]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SERIES_CLASS = re.compile(r"^\s*class\s+(\w+)\s*(?:final\s*)?:\s*public\s+(?:spectra::)?Series\b", re.M)

SERIALIZER = "src/doc/series_data.cpp"
DOC_PROPS = "src/doc/generated/doc_state_props.hpp"
DOC_KIND = re.compile(r"#define SPECTRA_DOC_SERIES_KIND\(X\)((?:.*\\\n)*.*)")
TESTS = [
    "tests/unit/test_figure_serializer.cpp",
    "tests/unit/test_multiproc_snapshot.cpp",
    "tests/unit/test_figure_manager.cpp",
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
    m = DOC_KIND.search((root / DOC_PROPS).read_text(encoding="utf-8", errors="replace"))
    if not m:
        print(f"{DOC_PROPS}: no SPECTRA_DOC_SERIES_KIND list")
        return 1
    doc_kinds = set(re.findall(r"X\(\w+,\s*spectra::(\w+)\)", m.group(1)))

    findings: list[str] = []
    for name, header in classes:
        if not re.search(rf"dynamic_cast<\s*(?:const\s+)?{name}\s*\*\s*>", serializer):
            findings.append(f"{header}: {name} is not saved by {SERIALIZER}")
        if name not in doc_kinds:
            findings.append(f"{header}: {name} has no table in the SeriesKind union of "
                            "src/doc/schema/doc_state.fbs")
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
