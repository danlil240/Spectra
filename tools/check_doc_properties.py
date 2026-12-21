#!/usr/bin/env python3
"""Fail when a public setter is neither in the document state nor excluded.

The generated document tests (src/doc/generated/) prove that every property
in src/doc/schema/doc_state.fbs survives a save.  They cannot see a property
nobody put in the schema.  So every public setter of the classes that make up
a figure must either be called by the mapping (src/doc/*_state.cpp and the
generated src/doc/generated/doc_state_mapping.cpp, which write every schema
field back through the public API, and src/doc/series_data.cpp, which does the
samples) or be listed in
src/doc/schema/excluded_setters.txt with the reason it is not saved.

A setter is a public, non-const member function declared in a class body in
include/spectra/ that takes at least one argument and returns void or a
reference to its class.  Inherited setters are checked once per leaf class
(Axes3D::show_border apart from Axes::show_border).  A call counts for the
type of its receiver: a variable declared with a class type or made by a cast,
a template helper's parameter (counted for the argument's type at each call
site), and a base class reference (counted for every subclass).

An entry names the class (Axes3D::show_border) or the class that declares the
setter (AxesBase::show_border, for every subclass).  An entry that covers no
unsaved setter is an error too, so the list stays current.

Not seen: properties set through a non-const accessor or a public field, and
calls through receivers whose type the scan cannot tell (an `auto` that is not
a cast).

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
MAPPING_GLOBS = ["src/doc/*_state.cpp", "src/doc/generated/doc_state_mapping.cpp",
                 "src/doc/series_data.cpp"]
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


BASES = re.compile(r"^\s*class\s+(?:SPECTRA_API\s+)?(\w+)\s*(?:final\s*)?:\s*public\s+(\w+)", re.M)


def setters(root: Path) -> tuple[dict[str, set[str]], dict[str, str], dict[str, str]]:
    """(class -> own setter names, class -> header, class -> base class)."""
    own: dict[str, set[str]] = {}
    where: dict[str, str] = {}
    base: dict[str, str] = {}
    for rel in HEADERS:
        text = strip_comments((root / rel).read_text(encoding="utf-8"))
        base.update(dict(BASES.findall(text)))
        for cls, body, is_struct in class_bodies(text):
            where.setdefault(cls, rel)
            names = own.setdefault(cls, set())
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
                names.add(name)
    return own, where, base


def lineage(cls: str, base: dict[str, str]) -> list[str]:
    """@p cls and its bases, nearest first."""
    out = [cls]
    while out[-1] in base:
        out.append(base[out[-1]])
    return out


KEYWORDS = {"if", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "alignof"}
FUNC = re.compile(r"\b(\w+)\s*\(([^(){};]*)\)\s*(?:const\s*)?(?:noexcept\s*)?\{")
TEMPLATE = re.compile(r"template\s*<([^>]*)>\s*$")


def function_bodies(text: str):
    """(name, parameter text, body, template parameter names) of each function."""
    for m in FUNC.finditer(text):
        if m.group(1) in KEYWORDS:
            continue
        depth, i = 1, m.end()
        while i < len(text) and depth:
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
        head = text[max(0, m.start() - 300) : m.start()]
        line_start = head.rfind(";")
        tm = re.search(r"template\s*<([^>]*)>[^;{}]*$", head[line_start + 1 :])
        tparams = set(re.findall(r"(?:class|typename)\s+(\w+)", tm.group(1))) if tm else set()
        yield m.group(1), m.group(2), text[m.end() : i - 1], tparams


def receivers(text: str, classes: set[str], tparams: set[str]) -> dict[str, str]:
    """Variable -> type, for variables of a known class or a template parameter."""
    types = "|".join(sorted(classes | tparams, key=len, reverse=True))
    out: dict[str, str] = {}
    for t, v in re.findall(rf"\b(?:spectra::)?({types})\s*[&*]+\s*(\w+)", text):
        out[v] = t
    for v, t in re.findall(
        rf"(\w+)\s*=\s*(?:dynamic|static)_cast\s*<\s*(?:const\s+)?(?:spectra::)?({types})\s*[&*]\s*>", text
    ):
        out[v] = t
    return out


CALL = re.compile(r"\b(\w+)\s*(?:\.|->)\s*([a-z_]\w*)\s*\(")
NEXT = re.compile(r"\s*\.\s*([a-z_]\w*)\s*\(")


def calls_on(text: str):
    """(receiver, method) for each call, following chains: a.f(x).g(y) gives a.f and a.g."""
    for m in CALL.finditer(text):
        yield m.group(1), m.group(2)
        i = m.end()
        while True:
            depth = 1
            while i < len(text) and depth:
                depth += {"(": 1, ")": -1}.get(text[i], 0)
                i += 1
            n = NEXT.match(text, i)
            if not n:
                break
            yield m.group(1), n.group(1)
            i = n.end()


def mapped_calls(root: Path, classes: set[str]) -> dict[str, set[str]]:
    """Type -> member functions the mapping calls on receivers of that type."""
    funcs = []
    for path in sorted(p for g in MAPPING_GLOBS for p in root.glob(g)):
        funcs += list(function_bodies(strip_comments(path.read_text(encoding="utf-8"))))
    calls: dict[str, set[str]] = {}
    # A template helper: the calls on each of its parameters, by position.
    helpers: dict[str, dict[int, set[str]]] = {}
    for name, params, body, tparams in funcs:
        if not tparams:
            continue
        plist = [p.strip() for p in params.split(",")]
        for pos, p in enumerate(plist):
            pm = re.match(rf"(?:const\s+)?({'|'.join(tparams)})\s*&+\s*(\w+)$", p)
            if pm and not p.startswith("const"):
                got = {meth for var, meth in calls_on(body) if var == pm.group(2)}
                helpers.setdefault(name, {}).setdefault(pos, set()).update(got)
    for name, params, body, tparams in funcs:
        text = params + " {" + body
        recv = receivers(text, classes, tparams)
        for var, method in calls_on(text):
            if recv.get(var) in classes:
                calls.setdefault(recv[var], set()).add(method)
        for helper, by_pos in helpers.items():
            for args in re.findall(rf"\b{helper}\s*\(([^;]*?)\)\s*;", body):
                parts = [a.strip() for a in args.split(",")]
                for pos, methods in by_pos.items():
                    if pos < len(parts):
                        var = parts[pos].lstrip("*&")
                        if recv.get(var) in classes:
                            calls.setdefault(recv[var], set()).update(methods)
    return calls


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

    own, where, base = setters(args.root)
    classes = set(own)
    calls = mapped_calls(args.root, classes)
    leaves = sorted(c for c in classes if c not in base.values()
                    and any(own.get(k) for k in lineage(c, base)))

    # Leaf::name -> declaring class, for every setter a leaf has and the
    # mapping does not call on it or on one of its bases.
    unmapped: dict[str, str] = {}
    total = 0
    for leaf in leaves:
        chain = lineage(leaf, base)
        seen_calls = set().union(*(calls.get(c, set()) for c in chain))
        for decl in chain:
            for name in own.get(decl, ()):
                key = f"{leaf}::{name}"
                if key in unmapped:
                    continue
                total += 1
                if name not in seen_calls:
                    unmapped.setdefault(key, decl)
    if args.list:
        for k in sorted(unmapped):
            print(f"{k}  (declared in {unmapped[k]})")
        return 0

    excl = excluded(args.root)
    used: set[str] = set()
    errors = []
    for key, decl in sorted(unmapped.items()):
        name = key.split("::")[1]
        hit = key if key in excl else f"{decl}::{name}" if f"{decl}::{name}" in excl else None
        if hit:
            used.add(hit)
        else:
            keys = key if decl == key.split("::")[0] else f"{key} or {decl}::{name}"
            errors.append(f"{where.get(decl, '?')}: {key} is not in the document state "
                          f"(map it in src/doc/schema/doc_state.fbs or src/doc/*_state.cpp, "
                          f"or list {keys} "
                          f"in {EXCLUDED} with a reason)")
    for key, reason in sorted(excl.items()):
        if not reason:
            errors.append(f"{EXCLUDED}: {key} has no reason")
        if key not in used:
            errors.append(f"{EXCLUDED}: {key} covers no unsaved setter (gone, or mapped now); remove it")
    if errors:
        print("Every public setter must be saved or excluded with a reason:")
        for e in errors:
            print("  " + e)
        return 1
    print(f"{total} setters of {len(leaves)} classes: {total - len(unmapped)} mapped, "
          f"{len(unmapped)} excluded by {len(excl)} entries.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
