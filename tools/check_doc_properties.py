#!/usr/bin/env python3
"""Fail when a public setter is neither in the document state nor excluded.

The generated document tests (src/doc/generated/) prove that every property
in src/doc/schema/doc_state.fbs survives a save.  They cannot see a property
nobody put in the schema.  So every public setter of the classes that make up
a figure must either be called by the hand mapping (src/doc/*_state.cpp, which writes
every schema field back through the public API, and src/doc/series_data.cpp,
which does the samples) or be listed in
src/doc/schema/excluded_setters.txt with the reason it is not saved.

A setter is a public, non-const member function declared in a class body in
include/spectra/ that takes at least one argument and returns void or a
reference to its class.  An excluded setter that is no longer declared, or is
now mapped, is an error too, so the list stays current.

Usage: tools/check_doc_properties.py [--root DIR] [--list]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

HEADERS = [
    "include/spectra/figure.hpp",
    "include/spectra/axes.hpp",
    "include/spectra/axes3d.hpp",
    "include/spectra/annotation.hpp",
    "include/spectra/series.hpp",
    "include/spectra/series3d.hpp",
    "include/spectra/series_image.hpp",
    "include/spectra/series_shapes.hpp",
    "include/spectra/series_shapes3d.hpp",
    "include/spectra/series_stats.hpp",
    "include/spectra/chunked_series.hpp",
    "include/spectra/custom_series.hpp",
]
MAPPING_GLOBS = ["src/doc/*_state.cpp", "src/doc/series_data.cpp"]
EXCLUDED = "src/doc/schema/excluded_setters.txt"

CLASS_HEAD = re.compile(r"^\s*(?:class|struct)\s+(?:SPECTRA_API\s+)?(\w+)\b[^;{]*\{", re.M)
ACCESS = re.compile(r"^\s*(public|private|protected)\s*:", re.M)
# return type, name, parameters, qualifiers up to the body or ';'
METHOD = re.compile(
    r"^\s*(?:virtual\s+|static\s+|inline\s+|\[\[nodiscard\]\]\s+)*"
    r"(?P<ret>[\w:<>,\s]+?[&*]?)\s+(?P<name>[a-z_]\w*)\s*\((?P<args>[^()]*(?:\([^()]*\)[^()]*)*)\)"
    r"(?P<quals>[^;{]*)",
    re.M,
)


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def class_bodies(text: str):
    """(class name, body text) for each top-level class or struct."""
    for m in CLASS_HEAD.finditer(text):
        depth, i = 1, m.end()
        while i < len(text) and depth:
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
        yield m.group(1), text[m.end() : i - 1], m.group(0).lstrip().startswith("struct")


def public_parts(body: str, is_struct: bool) -> str:
    """The public text of a class body, at its own nesting level only."""
    out, access, depth, start = [], "public" if is_struct else "private", 0, 0
    flat = []
    for i, c in enumerate(body):
        if c == "{":
            if depth == 0:
                flat.append(body[start:i] + "{")
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                start = i
    flat.append(body[start:])
    text = "".join(flat)
    pos = 0
    for m in ACCESS.finditer(text):
        if access == "public":
            out.append(text[pos : m.start()])
        access, pos = m.group(1), m.end()
    if access == "public":
        out.append(text[pos:])
    return "\n".join(out)


def setters(root: Path) -> dict[str, str]:
    """Class::name -> header, for every public setter."""
    found: dict[str, str] = {}
    for rel in HEADERS:
        text = strip_comments((root / rel).read_text(encoding="utf-8"))
        for cls, body, is_struct in class_bodies(text):
            for m in METHOD.finditer(public_parts(body, is_struct)):
                ret, name, args, quals = (m.group(g).strip() for g in ("ret", "name", "args", "quals"))
                if not args or args == "void" or "const" in quals.split("=")[0].split("->")[0]:
                    continue
                if name.startswith(("operator", "get_", "is_", "has_", "find_", "for_each")):
                    continue
                ret_base = ret.replace("const", "").replace("spectra::", "").strip()
                if ret_base not in ("void", f"{cls}&", "Self&") and not ret_base.endswith(f"{cls}&"):
                    continue
                if "=" in quals and "delete" in quals:
                    continue
                found.setdefault(f"{cls}::{name}", rel)
    return found


def mapped_names(root: Path) -> set[str]:
    names: set[str] = set()
    for path in sorted(p for g in MAPPING_GLOBS for p in root.glob(g)):
        text = strip_comments(path.read_text(encoding="utf-8"))
        names.update(re.findall(r"(?:\.|->)\s*([a-z_]\w*)\s*\(", text))
    return names


def excluded(root: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    for line in (root / EXCLUDED).read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, _, reason = line.partition(" ")
        out[key] = reason.strip()
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--list", action="store_true", help="print every unmapped setter and exit")
    args = ap.parse_args()

    found = setters(args.root)
    mapped = mapped_names(args.root)
    unmapped = {k: v for k, v in found.items() if k.split("::")[1] not in mapped}
    if args.list:
        for k in sorted(unmapped):
            print(k)
        return 0

    excl = excluded(args.root)
    errors = []
    for key in sorted(unmapped):
        if key not in excl:
            errors.append(f"{unmapped[key]}: {key} is not in the document state "
                          f"(map it in src/doc/*_state.cpp, or list it in {EXCLUDED} with a reason)")
    for key, reason in sorted(excl.items()):
        if not reason:
            errors.append(f"{EXCLUDED}: {key} has no reason")
        if key not in found:
            errors.append(f"{EXCLUDED}: {key} is not a public setter any more; remove it")
        elif key not in unmapped:
            errors.append(f"{EXCLUDED}: {key} is mapped now; remove it from the list")
    if errors:
        print("Every public setter must be saved or excluded with a reason:")
        for e in errors:
            print("  " + e)
        return 1
    print(f"{len(found)} public setters: {len(found) - len(unmapped)} mapped, {len(excl)} excluded.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
