#!/usr/bin/env python3
"""Generate the document-state code from src/doc/schema/doc_state.fbs.

flatc exports the schema in binary form (--binary --schema) and dumps
it as JSON through flatbuffers' reflection.fbs, so this script needs only the
standard library.  It writes:

  src/doc/generated/doc_state_props.hpp
        per node table (`node` attribute): a property ID enum (the field's
        slot, so IDs are stable), the property table (name, save / undo flags,
        `affects`), diff() and copy_props()
  src/doc/generated/doc_state_tests.inc
        round-trip tests: every property through the file encoding and through
        the mapping to its C++ class
  src/doc/generated/doc_state_mapping.hpp, doc_state_mapping.cpp
        the mapping between a node's state and its C++ object for every field
        not marked `map: "manual"`: capture() / apply() for a node without
        manual fields, capture_generated() / apply_generated() for the hand
        code in src/doc/*_state.cpp to call otherwise
  python/spectra/_doc_schema.py
        the schema as data, for the Python client's REQ_SET_PROPERTIES encoder
        and its set() / properties()
  docs/python_properties.md
        every property the Python client can set: type, default, range, note
  rust/src/generated/props.rs
        the Rust client's property enums, one per node table, and the enums of
        their values that rust/src/style.rs does not have
  rust/src/generated/props_test.rs
        a sample of every Rust property and how to read it back, for the tests

The state types are flatc's object API (fb::AxesStateT), compiled at build
time by cmake/CompileFlatBuffers.cmake; this script does not write them.

Before generating it checks with `flatc --conform` that the schema is an
evolution of src/doc/schema/baseline/doc_state.fbs: fields only appended or
deprecated, none retyped, moved or removed.  Saved files and messages depend on
that.  Copy the schema over the baseline only when no saved data uses the
fields that changed.

flatc is the one the C++ build fetches (build/_deps/flatbuffers-build/flatc)
unless --flatc or FLATC says otherwise; reflection.fbs is found next to its
sources, or given with --reflection.  CI runs it with --check.

Usage: tools/generate_doc_state.py [--check] [--flatc PATH] [--reflection PATH]
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCHEMA = ROOT / "src/doc/schema/doc_state.fbs"
BASELINE = ROOT / "src/doc/schema/baseline/doc_state.fbs"

AFFECTS = {"none": "None", "style": "Style", "view": "View", "layout": "Layout"}
# How a field maps to its C++ object (see gen_mapping_source).
MAP_ATTRS = {"get", "set", "member", "clear", "clamp", "map"}
# Attributes that only fields of node tables take.
NODE_ATTRS = {"save", "undo", "affects"} | MAP_ATTRS
# The Python client's series types (Series.series_type) and the state table each
# adds to SeriesState.
PY_SERIES_TABLES = {
    "line": "LineState", "scatter": "ScatterState", "bar": "BarState",
    "histogram": "HistogramState", "band": "BandState", "stem": "StemState",
    "image": "ImageState", "contour": "ContourState", "line3d": "Line3DState",
    "scatter3d": "Scatter3DState", "surface": "SurfaceState",
}
# Node tables of series no Python method makes (sp.boxplot() draws with lines).
# One that gets a method moves up, and its properties are then listed and tested.
PY_NO_CLIENT = {
    "BoxPlotState", "ViolinState", "MeshState", "ChunkedLineState", "ShapesState",
    "Shapes3DState", "CustomState", "StatesState",
}
# The Rust client's series types (SeriesKind) and their tables; the types it has
# no method for, as above.
RUST_SERIES_TABLES = {
    "Line": "LineState", "Scatter": "ScatterState", "Bar": "BarState",
    "Histogram": "HistogramState", "Band": "BandState", "Stem": "StemState",
    "Box": "BoxPlotState", "Violin": "ViolinState", "Image": "ImageState",
    "Contour": "ContourState", "Line3d": "Line3DState", "Scatter3d": "Scatter3DState",
    "Surface": "SurfaceState",
}
RUST_NO_CLIENT = {
    "MeshState", "ChunkedLineState", "ShapesState", "Shapes3DState", "CustomState",
    "StatesState",
}
RUST_NO_PROPERTY = {("AxesState", "marked_ranges")}   # lists of tables have no Rust type
# Schema enums that are an enum of rust/src/style.rs: its name and its variants in
# the schema's order.
RUST_ENUMS = {
    "ScaleType": ("Scale", "Linear Log Log2 Sqrt"),
    "BarMode": ("BarMode", "Grouped Stacked Overlay"),
    "ShareAxes": ("Share", "None All Row Col"),
    "LightMode": ("LightMode", "Fixed Headlight"),
    "HAlign": ("HAlign", "Left Center Right"),
    "VAlign": ("VAlign", "Top Middle Bottom"),
    "LineStyle": ("LineStyle", "None Solid Dashed Dotted DashDot DashDotDot"),
    "MarkerStyle": ("Marker", "None Point Circle Plus Cross Star Square Diamond TriangleUp "
                    "TriangleDown TriangleLeft TriangleRight Pentagon Hexagon FilledCircle "
                    "FilledSquare FilledDiamond FilledTriangle HLine VLine"),
    "DrawStyle": ("DrawStyle", "Default StepsPre StepsMid StepsPost"),
    "DenseLineMode": ("DenseMode", "Auto Exact Density"),
}
# The others are generated: what each is (and the values Rust leaves out).
RUST_NEW_ENUMS = {
    "AutoscaleMode": "How an axes finds the limits that are not set.",
    "TickDirection": "The side of the axes border the ticks are on.",
    "LegendPosition": "Where the legend is.",
    "BoxStyle": "The box drawn around a 3D axes.",
    "Projection": "The projection of a 3D axes' camera.",
    "UpAxis": "The axis that points up in a 3D axes.",
    "BlendMode": "How a 3D series is blended over what is behind it.",
    "ColormapType": "A built-in colormap.",
    "Interpolation": "How an image is drawn between its cells' centres.",
    "ImageOrigin": "Where row 0 of an image is.",
    "BarOrientation": "Which way bars grow.",
}
RUST_ENUM_SKIP = {("ColormapType", "Custom")}   # a list of colours: Colormap::Colors
# Structs and tables: the Rust type (None is absent), and the fields the Rust side
# knows.  Tables are borrowed by the encoder, structs copied.
RUST_OBJECTS = {
    "Color": ("Color", "r g b a"),
    "Limits": ("(f64, f64)", "lower upper"),
    "Range": ("(f32, f32)", "lower upper"),
    "Coordinate": ("f64", "value"),
    "Vec2": ("(f32, f32)", "x y"),
    "Vec3": ("[f64; 3]", "x y z"),
    "Extent": ("[f64; 4]", "x0 x1 y0 y1"),
    "Ticks": ("Ticks", "positions labels"),
    "TextBox": ("TextBox", "pad fill edge edge_width"),
    "SpectrumState": ("Spectrum",
                      "view window nperseg overlap linear unit source live taken amplitude "
                      "detrend"),
}
RUST_SCALARS = {
    "Bool": "bool", "UByte": "u8", "Int": "i32", "UInt": "u32",
    "Float": "f32", "Double": "f64",
}
INTS = {"Byte", "UByte", "Short", "UShort", "Int", "UInt", "Long", "ULong"}
REALS = {"Float", "Double"}
CPP_SCALARS = {
    "Bool": "bool", "Byte": "int8_t", "UByte": "uint8_t", "Short": "int16_t", "UShort": "uint16_t",
    "Int": "int32_t", "UInt": "uint32_t", "Long": "int64_t", "ULong": "uint64_t",
    "Float": "float", "Double": "double",
}
# What the generated mapping includes: the headers of every node class.
MAPPING_INCLUDES = [
    "spectra/annotation.hpp", "spectra/axes.hpp", "spectra/axes3d.hpp", "spectra/camera.hpp",
    "spectra/chunked_series.hpp", "spectra/custom_series.hpp", "spectra/figure.hpp",
    "spectra/series.hpp", "spectra/series3d.hpp", "spectra/series_image.hpp",
    "spectra/series_shapes.hpp", "spectra/series_shapes3d.hpp", "spectra/series_stats.hpp",
]
HEADER = (
    "// Generated by tools/generate_doc_state.py from src/doc/schema/doc_state.fbs.\n"
    "// Do not edit: change the schema and run the generator.\n"
)


class SchemaError(Exception):
    pass


# ─── Reading the schema ─────────────────────────────────────────────────────


def find_flatc(arg: str | None) -> Path:
    for cand in (arg, os.environ.get("FLATC"), ROOT / "build/_deps/flatbuffers-build/flatc"):
        if cand and Path(cand).is_file():
            return Path(cand)
    raise SchemaError("flatc not found: build the C++ tree first, or pass --flatc / set FLATC")


def find_reflection(arg: str | None, flatc: Path) -> Path:
    cands = [arg, flatc.parent.parent / "flatbuffers-src/reflection/reflection.fbs"]
    for cand in cands:
        if cand and Path(cand).is_file():
            return Path(cand)
    raise SchemaError("reflection.fbs not found: pass --reflection")


def check_conform(flatc: Path) -> None:
    if not BASELINE.is_file():
        raise SchemaError(f"{BASELINE.relative_to(ROOT).as_posix()} is missing")
    r = subprocess.run([str(flatc), "--conform", str(BASELINE), str(SCHEMA)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        msg = (r.stderr or r.stdout).strip().splitlines()
        raise SchemaError("the schema does not conform to "
                          f"{BASELINE.relative_to(ROOT).as_posix()}: {msg[-1] if msg else r.returncode}")


def load_schema(flatc: Path, reflection: Path) -> dict:
    with tempfile.TemporaryDirectory() as tmp:
        run = lambda *a: subprocess.run([str(flatc), *a], check=True, cwd=tmp)  # noqa: E731
        run("--binary", "--schema", "--bfbs-builtins", "--bfbs-comments", "-o", tmp, str(SCHEMA))
        bfbs = Path(tmp) / (SCHEMA.stem + ".bfbs")
        run("--json", "--strict-json", "--raw-binary", "-o", tmp, str(reflection), "--", str(bfbs))
        return json.loads((Path(tmp) / (SCHEMA.stem + ".json")).read_text(encoding="utf-8"))


def attrs(entry: dict) -> dict[str, str]:
    return {kv["key"]: kv.get("value", "") for kv in entry.get("attributes") or []}


def cpp_name(qualified: str) -> str:
    return "::".join(qualified.split("."))


def short(qualified: str) -> str:
    return qualified.split(".")[-1]


def pascal(snake: str) -> str:
    return "".join(p[:1].upper() + p[1:] for p in snake.split("_"))


def in_slot_order(fields: list[dict]) -> list[dict]:
    return sorted(fields, key=lambda f: f.get("id", 0))


# ─── Sample values ──────────────────────────────────────────────────────────
# A value of each field that differs from its default, written as C++
# statements that set it on `target`.


def real_literal(v: float, base: str) -> str:
    text = repr(float(v))
    return text + "f" if base == "Float" else text


def value_range(field: dict) -> tuple[float, float]:
    text = attrs(field).get("range")
    if not text:
        return float("-inf"), float("inf")
    try:
        lo, hi = (float(x) for x in text.split())
    except ValueError:
        raise SchemaError(f"{field['name']}: range must be \"lo hi\", not \"{text}\"") from None
    return lo, hi


def scalar_sample(field: dict, schema: dict) -> str:
    t = field["type"]
    base = t["base_type"]
    given = attrs(field).get("sample")
    if base == "Bool":
        return "false" if field.get("default_integer", 0) else "true"
    if base in INTS and t.get("index", -1) >= 0:
        enum = schema["enums"][t["index"]]
        if given:
            return f"{cpp_name(enum['name'])}::{given}"
        default = field.get("default_integer", 0)
        other = next((v for v in enum["values"] if v.get("value", 0) != default), None)
        if other is None:
            raise SchemaError(f"{field['name']}: enum {enum['name']} has one value")
        return f"{cpp_name(enum['name'])}::{other['name']}"
    if given:
        return given
    lo, hi = value_range(field)
    if base in INTS:
        v = field.get("default_integer", 0) + 1
        return str(v if lo <= v <= hi else int(lo) if int(lo) != field.get("default_integer", 0) else int(hi))
    if base in REALS:
        d = field.get("default_real", 0.0)
        v = d + 1.5
        if not lo <= v <= hi:
            v = (lo + hi) / 2 if (lo + hi) / 2 != d else (lo + 3 * hi) / 4
        return real_literal(v, base)
    raise SchemaError(f"{field['name']}: no sample for {base}")


def vector_sample(field: dict, schema: dict) -> str:
    elem = field["type"]["element"]
    if elem == "String":
        return "{" + ", ".join(f'"{field["name"]}{i}"' for i in range(2)) + "}"
    if elem in REALS:
        return "{" + ", ".join(real_literal(0.25 * (i + 1), elem) for i in range(2)) + "}"
    if elem in INTS:
        return "{1, 2}"
    if elem == "Bool":
        return "{true, false}"
    if elem == "Obj":
        obj = schema["objects"][field["type"]["index"]]
        if obj.get("is_struct"):
            return "{" + ", ".join(struct_sample(obj, k) for k in range(2)) + "}"
        return None   # a vector of tables: see sample_statements
    raise SchemaError(f"{field['name']}: vectors of {elem} are not supported yet")


def struct_args(obj: dict, k: int = 0) -> str:
    """Constructor arguments of a sample struct; @p k makes another sample."""
    return ", ".join(
        real_literal(0.25 * (i + 1) + k, m["type"]["base_type"])
        if m["type"]["base_type"] in REALS
        else str(i + 1 + k)
        for i, m in enumerate(in_slot_order(obj["fields"]))
    )


def struct_sample(obj: dict, k: int = 0) -> str:
    return f"{cpp_name(obj['name'])}({struct_args(obj, k)})"


def union_members(field: dict, schema: dict) -> list[dict]:
    enum = schema["enums"][field["type"]["index"]]
    return [schema["objects"][v["union_type"]["index"]] for v in enum["values"] if v.get("value", 0)]


def union_sample(lhs: str, field: dict, schema: dict, member: dict) -> list[str]:
    """Statements that set union field @p lhs to a sample of @p member."""
    cls = cpp_name(member["name"]) + "T"
    out = [f"{cls} {field['name']}_value;"]
    for sub in in_slot_order(member["fields"]):
        if sub["type"]["base_type"] != "UType":
            out += sample_statements(f"{field['name']}_value", sub, schema)
    out.append(f"{lhs}.Set(std::move({field['name']}_value));")
    return out


def sample_statements(target: str, field: dict, schema: dict) -> list[str]:
    t = field["type"]
    base = t["base_type"]
    lhs = f"{target}.{field['name']}" if not target.endswith("->") else target + field["name"]
    if attrs(field).get("sample") == "none":   # hand code writes it only when needed
        return []
    if base == "String":
        return [f'{lhs} = "{attrs(field).get("sample", field["name"])}";']
    if base == "Vector":
        sample = vector_sample(field, schema)
        if sample is not None:
            return [f"{lhs} = {sample};"]
        obj = schema["objects"][t["index"]]
        out = []
        for _ in range(2):
            out.append(f"{lhs}.push_back(std::make_unique<{cpp_name(obj['name'])}T>());")
            for sub in in_slot_order(obj["fields"]):
                out += sample_statements(f"{lhs}.back()->", sub, schema)
        return out
    if base == "Union":
        return union_sample(lhs, field, schema, union_members(field, schema)[0])
    if base == "Obj":
        obj = schema["objects"][t["index"]]
        cls = cpp_name(obj["name"])
        if obj.get("is_struct"):
            if "native_inline" in attrs(field):
                return [f"{lhs} = {struct_sample(obj)};"]
            return [f"{lhs} = std::make_unique<{cls}>({struct_args(obj)});"]
        out = [f"{lhs} = std::make_unique<{cls}T>();"]
        for sub in in_slot_order(obj["fields"]):
            out += sample_statements(lhs + "->", sub, schema)
        return out
    if base in INTS or base in REALS or base == "Bool":
        return [f"{lhs} = {scalar_sample(field, schema)};"]
    raise SchemaError(f"{field['name']}: {base} fields are not supported yet")


# ─── Nodes ──────────────────────────────────────────────────────────────────


class Node:
    def __init__(self, obj: dict, schema: dict):
        self.obj = obj
        self.name = short(obj["name"])                       # AxesState
        self.base = self.name.removesuffix("State")          # Axes
        self.state = cpp_name(obj["name"]) + "T"             # spectra::doc::fb::AxesStateT
        self.cpp_class = attrs(obj)["node"]                  # spectra::Axes
        self.prop = self.base + "Prop"                       # AxesProp
        self.table = upper_snake(self.base) + "_PROPS"       # AXES_PROPS
        # A union is two slots: its type (UType, skipped) and its value.
        self.fields = [
            f for f in in_slot_order(obj["fields"])
            if not f.get("deprecated") and f["type"]["base_type"] != "UType"
        ]
        for f in self.fields:
            a = attrs(f)
            if a.get("affects") not in AFFECTS:
                raise SchemaError(
                    f"{self.name}.{f['name']}: affects must be one of {', '.join(AFFECTS)}"
                )
            sample_statements("s", f, schema)   # fail early on unsupported types
        # What a client sets by name and the tests try one by one: not a field that
        # only completes another one (sample: "none").
        self.public = [f for f in self.fields if attrs(f).get("sample") != "none"]
        # Field name -> (capture statements, apply statements), None when manual.
        self.maps = {f["name"]: field_mapping(self, f, schema) for f in self.fields}
        self.manual = [f["name"] for f in self.fields if self.maps[f["name"]] is None]


# ─── Mapping ────────────────────────────────────────────────────────────────
# Each field of a node maps to its C++ object `obj` through its getter and
# setter (`get`, `set`, both the field name by default) or through a data
# member (`member`, read and assigned).  The conversion follows the type: an
# enum casts to its cpp_type, Color and Vec3 go through state_util.hpp, an
# absent Limits clears (`clear`, by default clear_ + the setter), `clamp`
# bounds a number to its `range` before setting it.  `map: "manual"` leaves a
# field to the hand code in src/doc/*_state.cpp.


def cpp_number(v: float, base: str) -> str:
    return real_literal(v, base) if base in REALS else str(int(v))


def field_mapping(node: Node, f: dict, schema: dict) -> tuple[list[str], list[str]] | None:
    a = attrs(f)
    where = f"{node.name}.{f['name']}"
    if "map" in a:
        if a["map"] != "manual":
            raise SchemaError(f'{where}: map must be "manual"')
        if (MAP_ATTRS - {"map"}) & a.keys():
            raise SchemaError(f"{where}: a manual field takes no {' / '.join(sorted(MAP_ATTRS - {'map'}))}")
        return None
    t = f["type"]
    base = t["base_type"]
    lhs = f"s.{f['name']}"
    if "member" in a:
        if {"get", "set"} & a.keys():
            raise SchemaError(f"{where}: member replaces get and set")
        read = f"obj.{a['member']}"
        setter = None
        write = lambda v: [f"obj.{a['member']} = {v};"]   # noqa: E731
    else:
        get = a.get("get", f["name"])
        read = f"obj.{get}()" if get.isidentifier() else f"obj.{get}"
        setter = a.get("set", f["name"])
        write = lambda v: [f"obj.{setter}({v});"]   # noqa: E731
    enum = schema["enums"][t["index"]] if base in INTS and t.get("index", -1) >= 0 else None
    if "clamp" in a and (enum or base not in INTS | REALS):
        raise SchemaError(f"{where}: clamp is for numbers")
    if "clamp" in a and "range" not in a:
        raise SchemaError(f"{where}: clamp needs a range")
    obj = schema["objects"][t["index"]] if base == "Obj" else None
    limits = obj is not None and short(obj["name"]) == "Limits" and "native_inline" not in a
    if "clear" in a and not limits:
        raise SchemaError(f"{where}: clear is for an absent Limits")

    if enum:
        cpp = attrs(enum).get("cpp_type")
        if not cpp:
            raise SchemaError(f"{where}: enum {enum['name']} has no cpp_type")
        return ([f"{lhs} = static_cast<{cpp_name(enum['name'])}>({read});"],
                write(f"static_cast<{cpp}>({lhs})"))
    if base in INTS | REALS:
        value = lhs
        if "clamp" in a:
            lo, hi = value_range(f)
            value = f"std::clamp<{CPP_SCALARS[base]}>({lhs}, {cpp_number(lo, base)}, {cpp_number(hi, base)})"
        got = f"static_cast<{CPP_SCALARS[base]}>({read})" if base in INTS else read
        return [f"{lhs} = {got};"], write(value)
    if base in ("Bool", "String") or (base == "Vector" and t["element"] != "Obj"):
        return [f"{lhs} = {read};"], write(lhs)
    if obj is not None and obj.get("is_struct"):
        name = short(obj["name"])
        if name == "Color":
            # native_inline: a plain Color; otherwise std::optional<Color>.
            return [f"{lhs} = detail::color_state({read});"], write(f"detail::color_of({lhs})")
        if name == "Vec3" and "native_inline" in a:
            return [f"{lhs} = detail::vec3_state({read});"], write(f"detail::vec3_of({lhs})")
        if limits and setter:
            clear = a.get("clear", f"clear_{setter}")
            return ([f"{lhs} = detail::limits_state({read});"],
                    [f"if ({lhs})", f"    obj.{setter}({lhs}->lower(), {lhs}->upper());",
                     "else", f"    obj.{clear}();"])
    raise SchemaError(f'{where}: no generated mapping for this type: mark it map: "manual"')


def upper_snake(pascal_name: str) -> str:
    out = ""
    for i, ch in enumerate(pascal_name):
        if ch.isupper() and i:
            out += "_"
        out += ch.upper()
    return out


def check_value_tables(schema: dict) -> None:
    for obj in schema["objects"]:
        if "node" in attrs(obj):
            continue
        for f in obj["fields"]:
            if NODE_ATTRS & attrs(f).keys():
                raise SchemaError(f"{obj['name']}.{f['name']}: "
                                  f"{' / '.join(sorted(NODE_ATTRS & attrs(f).keys()))} belong on nodes")


# ─── Output ─────────────────────────────────────────────────────────────────


def gen_props(nodes: list[Node], schema: dict) -> str:
    o = [HEADER, "#pragma once\n"]
    o.append("#include <array>\n#include <cstdint>\n#include <cstring>\n#include <memory>\n#include <string>\n"
             "#include <string_view>\n#include <type_traits>\n#include <vector>\n\n#include \"doc_state_generated.h\"\n")
    o.append("namespace spectra::doc\n{\n")
    o.append("// What a change of a property invalidates (the schema's `affects`).\n"
             "enum class Affects : uint8_t\n{\n    None,\n    Style,\n    View,\n    Layout,\n};\n")
    o.append("// PropInfo::flags\ninline constexpr uint8_t PROP_SAVE = 1;   // saved and sent\n"
             "inline constexpr uint8_t PROP_UNDO = 2;   // undoable\n")
    o.append("struct PropInfo\n{\n    uint16_t         id;\n    std::string_view name;\n"
             "    uint8_t          flags;\n    Affects          affects;\n};\n")
    o.append("template <class State>\nstruct StateTraits;\n")
    o.append("namespace detail\n{\n"
             "template <class T>\nstd::string packed(const T& value)\n{\n"
             "    flatbuffers::FlatBufferBuilder fbb;\n"
             "    fbb.Finish(T::TableType::Pack(fbb, &value));\n"
             "    return {reinterpret_cast<const char*>(fbb.GetBufferPointer()), fbb.GetSize()};\n}\n"
             "// A value that is not a number is the same as itself: two sides that compare\n"
             "// their documents would else find a change for ever.\n"
             "template <class T>\nbool same_value(const T& a, const T& b)\n{\n"
             "    if (a == b)\n        return true;\n"
             "    if constexpr (std::is_trivially_copyable_v<T>)\n"
             "        return std::memcmp(&a, &b, sizeof(T)) == 0;\n"
             "    else if constexpr (requires { typename T::TableType; })\n"
             "        return packed(a) == packed(b);\n"
             "    else\n        return false;\n}\ntemplate <class T>\n"
             "bool same_value(const std::unique_ptr<T>& a, const std::unique_ptr<T>& b)\n{\n"
             "    return a && b ? same_value(*a, *b) : a == b;\n}\ntemplate <class T>\n"
             "bool same_value(const std::vector<T>& a, const std::vector<T>& b)\n{\n"
             "    if (a.size() != b.size())\n        return false;\n"
             "    for (size_t i = 0; i < a.size(); ++i)\n"
             "        if (!same_value(a[i], b[i]))\n            return false;\n"
             "    return true;\n}\n"
             "template <class T>\nvoid copy_value(T& dst, const T& src)\n{\n    dst = src;\n}\n"
             "template <class T>\nvoid copy_value(std::unique_ptr<T>& dst, const std::unique_ptr<T>& src)\n{\n"
             "    dst = src ? std::make_unique<T>(*src) : nullptr;\n}\n"
             "template <class T>\nvoid copy_value(std::vector<std::unique_ptr<T>>& dst,\n"
             "                const std::vector<std::unique_ptr<T>>& src)\n{\n"
             "    dst.clear();\n    dst.reserve(src.size());\n"
             "    for (const auto& v : src)\n"
             "        dst.push_back(v ? std::make_unique<T>(*v) : nullptr);\n}\n"
             "}   // namespace detail\n")
    for n in nodes:
        o.append(f"// ─── {n.name} ({n.cpp_class}) " + "─" * max(3, 60 - len(n.name) - len(n.cpp_class)) + "\n")
        enumerators = "".join(f"    {pascal(f['name'])} = {f.get('id', 0)},\n" for f in n.fields)
        o.append(f"enum class {n.prop} : uint16_t\n{{\n{enumerators}}};\n")
        rows = ""
        for f in n.fields:
            a = attrs(f)
            flags = " | ".join(x for x, k in (("PROP_SAVE", "save"), ("PROP_UNDO", "undo")) if k in a) or "0"
            rows += f"    {{{f.get('id', 0)}, \"{f['name']}\", {flags}, Affects::{AFFECTS[a['affects']]}}},\n"
        o.append(f"inline constexpr std::array<PropInfo, {len(n.fields)}> {n.table} = {{{{\n{rows}}}}};\n")
        checks = "".join(
            f"    if (!detail::same_value(a.{f['name']}, b.{f['name']}))\n"
            f"        out.push_back({n.prop}::{pascal(f['name'])});\n"
            for f in n.fields
        )
        ab = ("a", "b") if n.fields else ("", "")
        o.append(f"// Properties whose values differ between @p a and @p b, in ID order.\n"
                 f"inline std::vector<{n.prop}> diff(const {n.state}& {ab[0]}, const {n.state}& {ab[1]})\n{{\n"
                 f"    std::vector<{n.prop}> out;\n{checks}    return out;\n}}\n")
        cases = "".join(
            f"        case {n.prop}::{pascal(f['name'])}:\n"
            f"            detail::copy_value(dst.{f['name']}, src.{f['name']});\n            break;\n"
            for f in n.fields
        )
        sd = ("dst", "src", "props") if n.fields else ("", "", "")
        o.append(f"// Gives @p dst the values of @p props in @p src; the rest of @p dst stays.\n"
                 f"inline void copy_props({n.state}& {sd[0]}, const {n.state}& {sd[1]},\n"
                 f"                       const std::vector<{n.prop}>& {sd[2]})\n{{\n"
                 + (f"    for (const auto p : props)\n    {{\n        switch (p)\n        {{\n{cases}"
                    f"        }}\n    }}\n" if n.fields else "")
                 + "}\n")
        o.append(f"template <>\nstruct StateTraits<{n.state}>\n{{\n    using Prop = {n.prop};\n"
                 f"    static constexpr const auto&      props    = {n.table};\n"
                 f"    static constexpr std::string_view cpp_type = \"{n.cpp_class}\";\n}};\n")
    for e in schema["enums"]:
        if not e.get("is_union"):
            continue
        members = [schema["objects"][v["union_type"]["index"]] for v in e["values"] if v.get("value", 0)]
        if not any("node" in attrs(m) for m in members):
            continue   # a union of values (ColorSource)
        if not all("node" in attrs(m) for m in members):
            raise SchemaError(f"union {e['name']}: mixes node and value tables")
        rows = "".join(f" \\\n    X({short(m['name'])}, {attrs(m)['node']})" for m in members)
        o.append(f"// Members of union {short(e['name'])}: X(state table, C++ class).\n"
                 f"#define SPECTRA_DOC_{upper_snake(short(e['name']))}(X){rows}\n")
    o.append("// Names of @p props, comma separated (for messages).\n"
             "template <class State>\nstd::string prop_names(const std::vector<typename StateTraits<State>::Prop>& props)\n{\n"
             "    std::string out;\n    for (auto p : props)\n    {\n"
             "        if (!out.empty())\n            out += \", \";\n"
             "        for (const PropInfo& info : StateTraits<State>::props)\n"
             "            if (info.id == static_cast<uint16_t>(p))\n"
             "                out += info.name;\n    }\n"
             "    return out;\n}\n")
    o.append("}   // namespace spectra::doc\n")
    return "\n".join(o)


def gen_tests(nodes: list[Node], schema: dict) -> str:
    o = [HEADER]
    o.append("// Included by tests/unit/test_doc_state.cpp, which provides for each node\n"
             "// state type S:\n"
             "//   void check_defaults<S>()            a new C++ object reads back as S{}\n"
             "//   void check_property(const S&, P)    S differs from S{} in P alone and\n"
             "//                                       survives the file encoding and the\n"
             "//                                       mapping to and from the C++ object\n"
             "//   void check_state(const S&)          the same for a whole state\n"
             "//   void check_reset(const S&)          an object set to S, then to S{}, reads\n"
             "//                                       back as S{}\n")
    asserts = ""
    for e in schema["enums"]:
        cpp = attrs(e).get("cpp_type")
        for v in e["values"] if cpp else []:
            asserts += (f"static_assert(static_cast<int>({cpp}::{v['name']}) ==\n"
                        f"              static_cast<int>({cpp_name(e['name'])}::{v['name']}));\n")
    o.append(asserts)
    for n in nodes:
        suite = f"DocState{n.base}"
        o.append(f"TEST({suite}, DefaultsMatchANewObject)\n{{\n    check_defaults<{n.state}>();\n}}\n")
        if len(n.fields) > 1:
            o.append(f"TEST({suite}, PropertyIdsIncrease)\n{{\n"
                     f"    for (size_t i = 1; i < {n.table}.size(); ++i)\n"
                     f"        EXPECT_LT({n.table}[i - 1].id, {n.table}[i].id) << {n.table}[i].name;\n}}\n")
        for f in n.public:
            # A union gets one test per member type.
            cases = [("", sample_statements("s", f, schema))]
            if f["type"]["base_type"] == "Union":
                cases = [(short(m["name"]), union_sample(f"s.{f['name']}", f, schema, m))
                         for m in union_members(f, schema)]
            for suffix, stmts in cases:
                body = "".join(f"    {s}\n" for s in stmts)
                o.append(f"TEST({suite}, {pascal(f['name'])}{suffix})\n{{\n    {n.state} s;\n{body}"
                         f"    check_property(s, {n.prop}::{pascal(f['name'])});\n}}\n")
        dropped = {attrs(f).get("drops") for f in n.fields}
        body = "".join(f"    {s}\n" for f in n.fields if f["name"] not in dropped
                       for s in sample_statements("s", f, schema))
        o.append(f"TEST({suite}, AllProperties)\n{{\n    {n.state} s;\n{body}    check_state(s);\n}}\n")
        o.append(f"TEST({suite}, ResetsToDefaults)\n{{\n    {n.state} s;\n{body}    check_reset(s);\n}}\n")
    return "\n".join(o)


def gen_mapping_header(nodes: list[Node]) -> str:
    o = [HEADER, "#pragma once\n"]
    o.append("// The schema-mapped fields of the nodes whose capture() / apply()\n"
             "// (doc_state.hpp) are hand-written in src/doc/*_state.cpp because some\n"
             "// fields are `map: \"manual\"`.  capture_generated() reads every other\n"
             "// field, apply_generated() sets them in slot order; the hand code calls\n"
             "// them and maps the manual fields itself.  A node without manual fields\n"
             "// has its capture() / apply() in doc_state_mapping.cpp.\n")
    o.append("#include \"doc/doc_state.hpp\"\n")
    o.append("namespace spectra::doc\n{\n")
    for n in nodes:
        if n.manual and len(n.manual) < len(n.fields):
            note = textwrap.fill(f"{n.name}; manual: {', '.join(n.manual)}", 97,
                                 initial_indent="// ", subsequent_indent="// ")
            o.append(f"{note}\n"
                     f"void capture_generated(const {n.cpp_class}& obj, {n.state}& s);\n"
                     f"void apply_generated(const {n.state}& s, {n.cpp_class}& obj);\n")
    o.append("}   // namespace spectra::doc\n")
    return "\n".join(o)


def gen_mapping_source(nodes: list[Node]) -> str:
    o = [HEADER]
    includes = "".join(f"#include <{h}>\n" for h in MAPPING_INCLUDES)
    o.append(f"#include <algorithm>\n#include <cstdint>\n{includes}\n"
             "#include \"doc/generated/doc_state_mapping.hpp\"\n#include \"doc/state_util.hpp\"\n")
    o.append("namespace spectra::doc\n{\n")
    for n in nodes:
        if len(n.manual) == len(n.fields) and n.fields:
            continue   # all by hand
        mapped = [n.maps[f["name"]] for f in n.fields if n.maps[f["name"]] is not None]
        get = "".join(f"    {line}\n" for m in mapped for line in m[0])
        put = "".join(f"    {line}\n" for m in mapped for line in m[1])
        o.append(f"// ─── {n.name} ({n.cpp_class}) " + "─" * max(3, 60 - len(n.name) - len(n.cpp_class)) + "\n")
        if n.manual:
            o.append(f"void capture_generated(const {n.cpp_class}& obj, {n.state}& s)\n{{\n{get}}}\n")
            o.append(f"void apply_generated(const {n.state}& s, {n.cpp_class}& obj)\n{{\n{put}}}\n")
        elif mapped:
            o.append(f"{n.state} capture(const {n.cpp_class}& obj)\n{{\n    {n.state} s;\n{get}"
                     f"    return s;\n}}\n")
            o.append(f"void apply(const {n.state}& s, {n.cpp_class}& obj)\n{{\n{put}}}\n")
        else:
            o.append(f"{n.state} capture(const {n.cpp_class}&)\n{{\n    return {{}};\n}}\n")
            o.append(f"void apply(const {n.state}&, {n.cpp_class}&) {{}}\n")
    o.append("}   // namespace spectra::doc\n")
    return "\n".join(o)


def gen_python(nodes: list[Node], schema: dict) -> str:
    """The schema as data for the Python client's encoder (python/spectra/_doc_encode.py)."""

    def ref(t: dict, kind: str) -> str | None:
        i = t.get("index", -1)
        if i < 0:
            return None
        return short(schema[kind][i]["name"])

    o = [
        "# Generated by tools/generate_doc_state.py from src/doc/schema/doc_state.fbs.",
        "# Do not edit: change the schema and run the generator.",
        '"""The document state schema as data: what python/spectra/_doc_encode.py',
        "needs to write a node's state table for REQ_SET_PROPERTIES.",
        "",
        "OBJECTS[name] = (is_struct, minalign, bytesize, fields); each field is",
        "(name, slot, offset, base_type, element, ref), ref naming the enum or table",
        "of an enum, union, table or table vector.  A property's ID is its slot.",
        "ENUMS[name] = (is_union, {value name: value}, {value: member table}).",
        "NODES: the tables REQ_SET_PROPERTIES takes, by the C++ class they describe.",
        "SERIES_TABLES: the table each series type adds to SeriesState.",
        "PROPERTIES[node table][name] = (what set() takes, default, (lowest, highest) or",
        'None, note)."""',
        "",
        "OBJECTS = {",
    ]
    for obj in sorted(schema["objects"], key=lambda x: short(x["name"])):
        if short(obj["name"]) in ("FigureDoc",) or obj["name"].startswith("reflection."):
            continue
        o.append(
            f'    "{short(obj["name"])}": ({bool(obj.get("is_struct"))}, {obj.get("minalign", 1)}, '
            f'{obj.get("bytesize", 0)}, ('
        )
        for f in in_slot_order(obj["fields"]):
            if f.get("deprecated"):
                continue
            t = f["type"]
            base = t["base_type"]
            el = t.get("element")
            if base in ("Obj",) or (base == "Vector" and el == "Obj"):
                r = ref(t, "objects")
            elif base in ("Union", "UType") or base in INTS or base == "Bool":
                r = ref(t, "enums")
            else:
                r = None
            o.append(
                f'        ("{f["name"]}", {f.get("id", 0)}, {f.get("offset", 0)}, "{base}", '
                f'{repr(el) if el else None}, {repr(r) if r else None}),'
            )
        o.append("    )),")
    o.append("}")
    o.append("")
    o.append("ENUMS = {")
    for e in sorted(schema["enums"], key=lambda x: short(x["name"])):
        if e["name"].startswith("reflection."):
            continue
        values = {v["name"]: v.get("value", 0) for v in e["values"]}
        members = {}
        if e.get("is_union"):
            for v in e["values"]:
                if v.get("value", 0):
                    members[v["value"]] = short(schema["objects"][v["union_type"]["index"]]["name"])
        o.append(f'    "{short(e["name"])}": ({bool(e.get("is_union"))}, {values!r}, {members!r}),')
    o.append("}")
    o.append("")
    o.append("NODES = {")
    for n in nodes:
        o.append(f'    "{n.name}": "{n.cpp_class}",')
    o.append("}")
    o += ["", "SERIES_TABLES = {"]
    o += [f'    "{kind}": "{table}",' for kind, table in PY_SERIES_TABLES.items()]
    o += ["}", "", "PROPERTIES = {"]
    for n in nodes:
        o.append(f'    "{n.name}": {{')
        for f in n.public:
            o.append(f'        "{f["name"]}": {py_property(f, schema)!r},')
        o.append("    },")
    o.append("}")
    return "\n".join(o) + "\n"


# ─── The Python client's properties ─────────────────────────────────────────


def py_type(t: dict, schema: dict) -> str:
    """What the Python client's set() takes for a value of schema type @p t."""
    base = t["base_type"]
    if base == "Vector":
        el = t["element"]
        if el == "Obj":
            return "list of " + py_type({"base_type": "Obj", "index": t["index"]}, schema)
        return "list of " + ("strings" if el == "String" else "numbers")
    if base == "Union":
        name = short(schema["enums"][t["index"]]["name"])
        return {"ColorSource": "colour or None",
                "ColormapSource": "colormap name, list of colours or None"}[name]
    if base == "Obj":
        obj = schema["objects"][t["index"]]
        fields = [f["name"] for f in in_slot_order(obj["fields"])]
        if short(obj["name"]) == "Color":
            return "colour or None"
        if not obj.get("is_struct"):
            return "dict of " + ", ".join(fields) + " or None"
        return ("number" if len(fields) == 1 else "(" + ", ".join(fields) + ")") + " or None"
    if base == "Bool":
        return "bool"
    if base == "String":
        return "string"
    if t.get("index", -1) >= 0:
        return " | ".join(v["name"] for v in schema["enums"][t["index"]]["values"])
    return "int" if base in INTS else "number"


def py_property(field: dict, schema: dict) -> tuple:
    """(type, default, range, note) of a node field, for PROPERTIES."""
    t = field["type"]
    base = t["base_type"]
    if base == "Bool":
        default = bool(field.get("default_integer", 0))
    elif base in INTS and t.get("index", -1) >= 0:
        value = field.get("default_integer", 0)
        values = schema["enums"][t["index"]]["values"]
        default = next(v["name"] for v in values if v.get("value", 0) == value)
    elif base in INTS:
        default = field.get("default_integer", 0)
    elif base in REALS:
        # As written in the schema: a float's digits, not its double's.
        default = float(f"{field.get('default_real', 0.0):.7g}")
    else:
        default = {"String": "", "Vector": []}.get(base)
    bounds = None
    if "range" in attrs(field):
        bounds = value_range(field)
        if base in INTS:
            bounds = tuple(int(v) for v in bounds)
    note = " ".join(line.strip() for line in field.get("documentation") or [])
    return py_type(t, schema), default, bounds, note


def check_python_tables(nodes: list[Node]) -> None:
    known = set(PY_SERIES_TABLES.values()) | PY_NO_CLIENT
    known |= {"FigureState", "AxesState", "Axes3DState", "AnnotationState", "SeriesState"}
    names = {n.name for n in nodes}
    if names != known:
        raise SchemaError("PY_SERIES_TABLES / PY_NO_CLIENT do not match the node tables: "
                          + ", ".join(sorted(names ^ known)))
    # Series.set() takes the names of both tables.
    common = {f["name"] for n in nodes if n.name == "SeriesState" for f in n.fields}
    for n in nodes:
        clash = common & {f["name"] for f in n.fields}
        if n.name in PY_SERIES_TABLES.values() and clash:
            raise SchemaError(f"{n.name} repeats a SeriesState property: {', '.join(sorted(clash))}")


def gen_python_page(nodes: list[Node], schema: dict) -> str:
    o = [
        "<!-- Generated by tools/generate_doc_state.py from src/doc/schema/doc_state.fbs.",
        "     Do not edit: change the schema and run the generator. -->",
        "",
        "# Python properties",
        "",
        "Every property `set()` takes, on figures, axes, series and text annotations:",
        "",
        "```python",
        'fig.set(legend_position="TopLeft", margin_left=90)',
        'ax.set(minor_grid=False, tick_length=8, x_limits=(0, 10), tick_color="gray")',
        'series.set(line_style="--", width=3, color="C1")',
        "ax.properties()    # {name: type}, for the object at hand",
        "```",
        "",
        "- A wrong name or value raises `ValueError` before anything is sent.",
        "- A colour is a name, a hex string, `\"C<n>\"` or an RGB(A) tuple of numbers in 0..1.",
        "  `None` is what the table calls absent.",
        "- An enum takes the names listed (case, spaces, `-` and `_` do not matter); line styles,",
        "  markers and scales also take the usual short forms (`\"--\"`, `\"o\"`, `\"log\"`).",
        "- A `dict` may leave keys out; they get their defaults.",
        "",
    ]
    by_name = {n.name: n for n in nodes}
    sections = [
        ("Figure", "FigureState", ""), ("2D axes", "AxesState", ""), ("3D axes", "Axes3DState", ""),
        ("Text annotation", "AnnotationState", ""),
        ("Every series", "SeriesState", "These, and the ones of the series' type below."),
    ] + [(f"`{kind}` series", table, "") for kind, table in PY_SERIES_TABLES.items()]
    for title, table, text in sections:
        o += [f"## {title}", ""] + ([text, ""] if text else [])
        o += ["| Property | Type | Default | Notes |", "|---|---|---|---|"]
        for f in by_name[table].public:
            kind, default, bounds, note = py_property(f, schema)
            if bounds:
                note = f"{bounds[0]:.8g} to {bounds[1]:.8g}. {note}".strip()
            shown = f'"{default}"' if isinstance(default, str) else str(default)
            kind = kind.replace("|", "\\|")
            o.append(f"| `{f['name']}` | {kind} | `{shown}` | {note} |")
        o.append("")
    return "\n".join(o)


# ─── The Rust client's properties ───────────────────────────────────────────


def rust_prop(table: str) -> str:
    """Axes3DState -> Axes3dProp."""
    return table.removesuffix("State").replace("3D", "3d") + "Prop"


def rust_enum(enum: dict) -> tuple[str, list[tuple[str, int]]]:
    """(Rust enum, [(variant, value)]) of schema enum @p enum."""
    name = short(enum["name"])
    values = [(v["name"], v.get("value", 0)) for v in enum["values"]]
    if name in RUST_ENUMS:
        rust, variants = RUST_ENUMS[name][0], RUST_ENUMS[name][1].split()
        if len(variants) != len(values):
            raise SchemaError(f"RUST_ENUMS: {rust} has {len(variants)} variants, "
                              f"{name} has {len(values)} values")
        return rust, [(r, value) for r, (_name, value) in zip(variants, values)]
    if name not in RUST_NEW_ENUMS:
        raise SchemaError(f"enum {name} is neither in RUST_ENUMS nor in RUST_NEW_ENUMS")
    return name, [v for v in values if (name, v[0]) not in RUST_ENUM_SKIP]


def rust_object(obj: dict) -> str:
    """The Rust type of schema struct or table @p obj."""
    name = short(obj["name"])
    fields = " ".join(f["name"] for f in in_slot_order(obj["fields"]))
    if RUST_OBJECTS.get(name, ("", ""))[1] != fields:
        raise SchemaError(f"RUST_OBJECTS does not have {name} ({fields}): "
                          "its Rust type, encoder and check are written by hand")
    return RUST_OBJECTS[name][0]


def rust_type(field: dict, schema: dict) -> tuple[str, str]:
    """(Rust type, encoder value from a reference `v`) of a node field."""
    t = field["type"]
    base = t["base_type"]
    if base == "String":
        return "String", "Str(v)"
    if base == "Vector" and t["element"] in ("String", "Float", "Double"):
        return {"String": ("Vec<String>", "Strs(v)"), "Float": ("Vec<f32>", "Floats(v)"),
                "Double": ("Vec<f64>", "Doubles(v)")}[t["element"]]
    if base == "Union":
        name = short(schema["enums"][t["index"]]["name"])
        return {"ColorSource": ("ColorSpec", "ColorSource(*v)"),
                "ColormapSource": ("Colormap", "Colormap(v)")}[name]
    if base == "Obj":
        obj = schema["objects"][t["index"]]
        value = "*v" if obj.get("is_struct") else "v.as_ref()"
        return f"Option<{rust_object(obj)}>", f"{short(obj['name'])}({value})"
    if base in INTS and t.get("index", -1) >= 0:
        return rust_enum(schema["enums"][t["index"]])[0], "UByte(v.wire())"
    if base in RUST_SCALARS:
        return RUST_SCALARS[base], f"{base}(*v)"
    raise SchemaError(f"{field['name']}: no Rust type for {base}")


def rust_number(v: float, base: str) -> str:
    if base in INTS:
        return str(int(v))
    text = f"{v:.7g}" if base == "Float" else repr(float(v))
    return text if any(c in text for c in ".e") else text + ".0"


def rust_doc(field: dict, schema: dict) -> str:
    """The doc comment of a property: its name, default, range and note."""
    _type, default, bounds, note = py_property(field, schema)
    t = field["type"]
    if t["base_type"] == "Obj":
        shown = "`None`"
    elif t["base_type"] == "Union":
        shown = None
    elif t["base_type"] in INTS and t.get("index", -1) >= 0:
        _rust, variants = rust_enum(schema["enums"][t["index"]])
        shown = f"`{next(n for n, v in variants if v == field.get('default_integer', 0))}`"
    elif default in ("", []):
        shown = "empty"
    else:
        shown = f"`{str(default).lower() if isinstance(default, bool) else format(default, '.8g')}`"
    text = f"`{field['name']}`" + (f", default {shown}" if shown else "")
    if bounds:
        text += f", {bounds[0]:.8g} to {bounds[1]:.8g}"
    return f"{text}. {note.replace('Absent', '`None`')}".strip()


def check_rust_tables(nodes: list[Node]) -> None:
    known = set(RUST_SERIES_TABLES.values()) | RUST_NO_CLIENT
    known |= {"FigureState", "AxesState", "Axes3DState", "AnnotationState", "SeriesState"}
    names = {n.name for n in nodes}
    if names != known:
        raise SchemaError("RUST_SERIES_TABLES / RUST_NO_CLIENT do not match the node tables: "
                          + ", ".join(sorted(names ^ known)))


RUST_NODES = {   # node table -> (its node in REQ_SET_PROPERTIES, what has it)
    "FigureState": ("FIGURE", "a figure", "Figure::set"),
    "AxesState": ("AXES", "a 2D axes", "Axes::set"),
    "Axes3DState": ("AXES", "a 3D axes", "Axes::set"),
    "AnnotationState": ("ANNOTATION", "a text annotation", "TextAnnotation::set"),
    "SeriesState": ("SERIES", "every series", "Series::set"),
}


def rust_tables(nodes: list[Node]) -> list[Node]:
    """The nodes the Rust client sets, in the schema's order."""
    return [n for n in nodes if n.name not in RUST_NO_CLIENT]


def rust_props(node: Node) -> list[dict]:
    """The properties of @p node that the Rust client sets."""
    return [f for f in node.public if (node.name, f["name"]) not in RUST_NO_PROPERTY]


def gen_rust(nodes: list[Node], schema: dict) -> str:
    kinds = {table: kind for kind, table in RUST_SERIES_TABLES.items()}
    tables = rust_tables(nodes)
    enums = {}   # the new ones, in the order their properties come
    for n in tables:
        for f in rust_props(n):
            t = f["type"]
            if t["base_type"] in INTS and t.get("index", -1) >= 0:
                enum = schema["enums"][t["index"]]
                if short(enum["name"]) not in RUST_ENUMS:
                    enums[short(enum["name"])] = enum
    colormaps = next(e for e in schema["enums"] if short(e["name"]) == "ColormapType")
    enums["ColormapType"] = colormaps   # inside the union ColormapSource
    if set(enums) != set(RUST_NEW_ENUMS):
        raise SchemaError("RUST_NEW_ENUMS does not match the enums used: "
                          + ", ".join(sorted(set(enums) ^ set(RUST_NEW_ENUMS))))
    styles = sorted({rust for rust, _variants in RUST_ENUMS.values()})
    o = [
        HEADER.rstrip("\n"),
        "",
        "use crate::annotation::TextBox;",
        "use crate::color::{Color, ColorSpec};",
        "use crate::generated::{doc, fb};",
        "use crate::props::{Colormap, Field, Prop, Spectrum, Ticks, Value};",
        "use crate::series::SeriesKind;",
        f"use crate::style::{{{', '.join(styles)}}};",
        "",
    ]
    for n in tables:
        node, what, taker = RUST_NODES.get(
            n.name, ("SERIES_KIND", f"a [`SeriesKind::{kinds.get(n.name)}`] series", "Series::set"))
        name = rust_prop(n.name)
        o += [
            f"/// A property of {what}, for [`{taker}`](crate::{taker}).",
            "#[derive(Debug, Clone, PartialEq)]",
            "#[non_exhaustive]",
            f"pub enum {name} {{",
        ]
        fields = []
        for f in rust_props(n):
            rust, value = rust_type(f, schema)
            variant = pascal(f["name"])
            o += [f"    /// {rust_doc(f, schema)}", f"    {variant}({rust}),"]
            vt = f"doc::{n.name}::VT_{f['name'].upper()}"
            if f["name"] in ("box", "type"):
                vt += "_"   # flatc escapes Rust's keywords
            limits = "None"
            if "range" in attrs(f):
                lo, hi = value_range(f)
                limits = f"Some(({rust_number(lo, 'Double')}, {rust_number(hi, 'Double')}))"
            fields.append(f'            Self::{variant}(v) => Field::new("{f["name"]}", {vt}, '
                          f"Value::{value}, {limits}),")
        o += [
            "}",
            "",
            f"impl Prop for {name} {{",
            f"    const NODE: fb::PropertyNode = fb::PropertyNode::{node};",
            "    fn field(&self) -> Field<'_> {",
            "        match self {",
            *fields,
            "        }",
            "    }",
            "}",
            "",
        ]
    axes = [("Axes2d", "AxesProp", "a 2D axes"), ("Axes3d", "Axes3dProp", "a 3D axes")]
    series = [("Series", "SeriesProp", "every series")]
    series += [(kind, rust_prop(t), f"a [`SeriesKind::{kind}`] series")
               for kind, t in RUST_SERIES_TABLES.items()]
    for any_name, taker, members in (("AnyAxesProp", "Axes::set", axes),
                                     ("AnySeriesProp", "Series::set", series)):
        o += [
            f"/// What [`{taker}`](crate::{taker}) takes: each property enum converts to it.",
            "#[derive(Debug, Clone, PartialEq)]",
            "#[non_exhaustive]",
            f"pub enum {any_name} {{",
        ]
        for variant, prop, what in members:
            o += [f"    /// Of {what}.", f"    {variant}({prop}),"]
        o += ["}", ""]
        for variant, prop, _what in members:
            o += [f"impl From<{prop}> for {any_name} {{",
                  f"    fn from(p: {prop}) -> Self {{",
                  f"        Self::{variant}(p)",
                  "    }",
                  "}",
                  ""]
        o += [f"impl {any_name} {{",
              "    pub(crate) fn field(&self) -> Field<'_> {",
              "        match self {",
              *(f"            Self::{variant}(p) => p.field()," for variant, _p, _w in members),
              "        }",
              "    }"]
        if any_name == "AnySeriesProp":
            o += ["",
                  "    /// The only series type that has it; `None`: they all do.",
                  "    pub(crate) fn kind(&self) -> Option<SeriesKind> {",
                  "        match self {",
                  "            Self::Series(_) => None,",
                  *(f"            Self::{kind}(_) => Some(SeriesKind::{kind}),"
                    for kind in RUST_SERIES_TABLES),
                  "        }",
                  "    }"]
        o += ["}", ""]
    for name, enum in enums.items():
        o += [
            f"/// {RUST_NEW_ENUMS[name]}",
            "#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]",
            "#[non_exhaustive]",
            "#[repr(u8)]",
            f"pub enum {name} {{",
        ]
        for variant, value in rust_enum(enum)[1]:
            words = upper_snake(variant).replace("_", " ").capitalize()
            doc = f"The `{variant.lower()}` colormap" if name == "ColormapType" else words
            if (name, variant) == ("ColormapType", "None"):
                doc = "No colormap"
            o += [f"    /// {doc}.", f"    {variant} = {value},"]
        o += ["}", "", f"impl {name} {{",
              "    pub(crate) fn wire(self) -> u8 {", "        self as u8", "    }", "}", ""]
    return "\n".join(o)


def rust_sample(field: dict, schema: dict) -> str:
    """A value of a property that differs from its default."""
    t = field["type"]
    base = t["base_type"]
    name = field["name"]
    if base == "Bool":
        return "false" if field.get("default_integer", 0) else "true"
    if base == "String":
        text = {"style_name": "paper"}.get(name, name)   # one of PlotStyle's
        return f'"{text}".into()'
    if base == "Vector":
        return f'vec!["{name}0".into(), "{name}1".into()]' if t["element"] == "String" \
            else "vec![1.5, 2.5]"
    if base == "Union":
        return {"ColorSource": "ColorSpec::Letter('r')",
                "ColormapSource": "Colormap::Builtin(ColormapType::Plasma)",
                }[short(schema["enums"][t["index"]]["name"])]
    if base == "Obj":
        return f"Some({RUST_SAMPLES[short(schema['objects'][t['index']]['name'])]})"
    if base in INTS and t.get("index", -1) >= 0:
        rust, variants = rust_enum(schema["enums"][t["index"]])
        other = next(n for n, v in variants if v != field.get("default_integer", 0))
        return f"{rust}::{other}"
    lo, hi = value_range(field)
    default = field.get("default_integer", 0) if base in INTS else field.get("default_real", 0.0)
    value = default + (1 if base in INTS else 1.5)
    if not lo <= value <= hi:
        value = int(lo) if base in INTS else (lo + hi) / 2
    if value == default:
        raise SchemaError(f"{name}: no sample other than its default")
    return rust_number(value, base)


RUST_SAMPLES = {
    "Color": "Color::rgba(0.25, 0.5, 0.75, 1.0)",
    "Limits": "(0.25, 0.5)",
    "Range": "(0.25, 0.5)",
    "Coordinate": "0.25",
    "Vec2": "(0.25, 0.5)",
    "Vec3": "[0.25, 0.5, 0.75]",
    "Extent": "[0.25, 0.5, 0.75, 1.0]",
    "Ticks": 'Ticks { positions: vec![1.5, 2.5], labels: vec!["a".into(), "b".into()] }',
    "TextBox": "TextBox { pad: 5.5, face: Some(Color::rgb(0.25, 0.5, 0.75)), "
               "edge: Some(Color::rgb(0.5, 0.25, 0.0)), edge_width: 2.5 }",
    "SpectrumState": 'Spectrum { view: 1, window: 2, nperseg: 256, overlap: 0.25, linear: true, '
                     'unit: 3, source: "source".into(), live: true, taken: "taken".into(), '
                     'amplitude: true, detrend: 2 }',
}


def gen_rust_test(nodes: list[Node], schema: dict) -> str:
    kinds = {table: kind for kind, table in RUST_SERIES_TABLES.items()}
    reads = {   # the node's table in a FigureDoc
        "FigureState": "d.figure()",
        "AxesState": "d.axes()?.get(0).axes_as_axes_state()",
        "Axes3DState": "d.axes()?.get(0).axes_as_axes_3_dstate()",
        "AnnotationState": "Some(d.axes()?.get(0).annotations()?.get(0))",
        "SeriesState": "d.series()?.iter().next_back()?.series()",
    }
    o = [HEADER.rstrip("\n"), "",
         "use crate::props::*;",
         "use crate::set_props_it::{Same, Sampled};",
         "use crate::{BarMode, Color, ColorSpec, DenseMode, DrawStyle, HAlign, LightMode, LineStyle,",
         "    Marker, Scale, Share, TextBox, VAlign};",
         "use crate::generated::doc;",
         "",
         "/// `$f!(SeriesKind variant, property enum)` for each series type's own table.",
         "macro_rules! each_series_table {",
         "    ($f:ident) => {"]
    o += [f"        $f!({kind}, {rust_prop(t)});" for kind, t in RUST_SERIES_TABLES.items()]
    o += ["    };", "}", "pub(crate) use each_series_table;", ""]
    for n in rust_tables(nodes):
        read = reads.get(n.name)
        if read is None:
            # flatc splits before a digit and after it: Line3DState -> line_3_dstate.
            snake = upper_snake(n.name).lower().replace("3_d_state", "_3_dstate")
            read = f"d.series()?.iter().next_back()?.kind_as_{snake}()"
        o += [f"impl Sampled for {rust_prop(n.name)} {{",
              f"    type State<'a> = doc::{n.name}<'a>;",
              "    fn samples() -> Vec<(u16, Self)> {",
              "        vec!["]
        for f in rust_props(n):
            o.append(f"            ({f.get('id', 0)}, Self::{pascal(f['name'])}"
                     f"({rust_sample(f, schema)})),")
        o += ["        ]", "    }",
              "    fn is_in(&self, s: &Self::State<'_>) -> bool {",
              "        match self {"]
        for f in rust_props(n):
            t, name = f["type"], f["name"]
            got = f"s.{name}{'_' if name in ('box', 'type') else ''}()"
            value = "v"
            if t["base_type"] == "Union":
                got = {"color": "s.color_as_letter_color().map(|c| c.letter())",
                       "colormap": "s.colormap_as_builtin_colormap().map(|c| c.type_().0)"}[name]
            elif t["base_type"] in INTS and t.get("index", -1) >= 0:
                value, got = "v.wire()", got + ".0"
            o.append(f"            Self::{pascal(name)}(v) => {value}.same({got}),")
        o += ["        }", "    }",
              "    fn root(state: &[u8]) -> Self::State<'_> {",
              f"        flatbuffers::root::<doc::{n.name}>(state).unwrap()",
              "    }",
              "    fn read<'a>(d: &doc::FigureDoc<'a>) -> Option<Self::State<'a>> {",
              f"        {read}",
              "    }",
              "}", ""]
    o += ["/// (variant, its value here, its value in the schema) of rust/src/style.rs's enums.",
          "pub(crate) fn style_values() -> Vec<(&'static str, u8, u8)> {", "    vec!["]
    for enum in schema["enums"]:
        name = short(enum["name"])
        if name in RUST_ENUMS:
            for (variant, _value), v in zip(rust_enum(enum)[1], enum["values"]):
                path = f"{RUST_ENUMS[name][0]}::{variant}"
                o.append(f'        ("{path}", {path}.wire(), doc::{name}::{v["name"]}.0),')
    o += ["    ]", "}", ""]
    return "\n".join(o)


def generate(schema: dict) -> dict[str, str]:
    check_value_tables(schema)
    nodes = [Node(obj, schema) for obj in schema["objects"] if "node" in attrs(obj)]
    if not nodes:
        raise SchemaError("no table has the node attribute")
    check_python_tables(nodes)
    check_rust_tables(nodes)
    return {
        "src/doc/generated/doc_state_props.hpp": gen_props(nodes, schema),
        "src/doc/generated/doc_state_tests.inc": gen_tests(nodes, schema),
        "src/doc/generated/doc_state_mapping.hpp": gen_mapping_header(nodes),
        "src/doc/generated/doc_state_mapping.cpp": gen_mapping_source(nodes),
        "python/spectra/_doc_schema.py": gen_python(nodes, schema),
        "docs/python_properties.md": gen_python_page(nodes, schema),
        "rust/src/generated/props.rs": gen_rust(nodes, schema),
        "rust/src/generated/props_test.rs": gen_rust_test(nodes, schema),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail when the files are stale")
    parser.add_argument("--flatc")
    parser.add_argument("--reflection")
    parser.add_argument("--schema-json", help="use this reflection JSON instead of running flatc")
    args = parser.parse_args()
    try:
        if args.schema_json:
            schema = json.loads(Path(args.schema_json).read_text(encoding="utf-8"))
        else:
            flatc = find_flatc(args.flatc)
            check_conform(flatc)
            schema = load_schema(flatc, find_reflection(args.reflection, flatc))
        files = generate(schema)
    except (SchemaError, subprocess.CalledProcessError) as e:
        print(f"generate_doc_state: {e}", file=sys.stderr)
        return 1

    stale = []
    for name, text in files.items():
        path = ROOT / name
        # Line endings may be CRLF in a Windows checkout.
        old = path.read_text(encoding="utf-8").replace("\r\n", "\n") if path.exists() else None
        if old == text:
            continue
        stale.append(path.relative_to(ROOT).as_posix())
        if not args.check:
            path.parent.mkdir(parents=True, exist_ok=True)
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
    if args.check and stale:
        print("stale, run tools/generate_doc_state.py: " + ", ".join(stale), file=sys.stderr)
        return 1
    if args.check:
        print("generated document-state code is up to date")
    else:
        print("wrote: " + (", ".join(stale) or "nothing (already up to date)"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
