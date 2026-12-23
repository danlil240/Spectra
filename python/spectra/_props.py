"""Property names and values as set() takes them -> what _doc_encode writes.

set() on a figure, axes, series or annotation takes the property names of the
document state schema (PROPERTIES in _doc_schema.py, printed in
docs/python_properties.md).  resolve() checks every name and value and raises
ValueError, so nothing is sent when one of them is wrong.
"""

from __future__ import annotations

import difflib
import math
import reprlib
from typing import Dict, Iterable, Tuple

from ._doc_schema import ENUMS, OBJECTS, PROPERTIES

_INT_RANGES = {
    "Byte": (-2**7, 2**7 - 1), "UByte": (0, 2**8 - 1),
    "Short": (-2**15, 2**15 - 1), "UShort": (0, 2**16 - 1),
    "Int": (-2**31, 2**31 - 1), "UInt": (0, 2**32 - 1),
    "Long": (-2**63, 2**63 - 1), "ULong": (0, 2**64 - 1),
}
_FLOAT32_MAX = 3.4028234663852886e38
_FIELDS = {t: {f[0]: f for f in OBJECTS[t][3]} for t in OBJECTS}


class _Bad(Exception):
    """A value that does not fit; the message says more than its type does."""


def properties(tables: Iterable[str]) -> Dict[str, str]:
    """{property name: what set() takes for it} of the node @p tables."""
    return {name: info[0] for t in tables for name, info in PROPERTIES[t].items()}


def resolve(tables: Tuple[str, ...], values: dict, what: str) -> Dict[str, dict]:
    """@p values by node table (only the tables that get any), ready to encode.

    @p what names the object in error messages ("a line series").  Enum values
    come back as ints, colours and structs as dicts.
    """
    out: Dict[str, dict] = {}
    for name, value in values.items():
        table = next((t for t in tables if name in PROPERTIES[t]), None)
        if table is None:
            raise ValueError(f"{what} has no property {name!r}{_nearest(name, tables)}; "
                             "properties() lists them")
        kind, _default, bounds, _note = PROPERTIES[table][name]
        _n, _slot, _offset, base, element, ref = _FIELDS[table][name]
        try:
            if ref == "ColormapSource" and value is not None:
                from ._series import colormap_source

                converted, reversed_ = colormap_source(value)
                # As set_colormap(): the name gives the direction ("viridis_r").
                if "colormap_reversed" not in values:
                    out.setdefault(table, {})["colormap_reversed"] = reversed_
            else:
                converted = _convert(base, element, ref, value)
            if bounds is not None and not bounds[0] <= converted <= bounds[1]:
                raise _Bad(f"must be {bounds[0]:.7g} to {bounds[1]:.7g}")
        except (_Bad, KeyError, TypeError, ValueError, OverflowError) as e:
            detail = f" ({e})" if str(e) else ""
            raise ValueError(
                f"{name}: expected {kind}, got {reprlib.repr(value)}{detail}") from None
        out.setdefault(table, {})[name] = converted
    return out


def _nearest(name: str, tables: Iterable[str]) -> str:
    names = [n for t in tables for n in PROPERTIES[t]]
    close = difflib.get_close_matches(str(name).lower(), names, n=3, cutoff=0.6)
    return "; did you mean " + " or ".join(repr(c) for c in close) + "?" if close else ""


def _convert(base, element, ref, value):
    if base == "Vector":
        if value is None:
            return []
        if isinstance(value, (str, bytes, dict)):
            raise _Bad("a list is needed")
        return [_convert(element, None, ref, v) for v in value]
    if base == "Union":
        return None if value is None else _color_source(value)
    if base == "Obj":
        if value is None:
            return None
        if ref == "Color":
            return _color(value)
        return _struct(ref, value) if OBJECTS[ref][0] else _table(ref, value)
    if base == "String":
        if not isinstance(value, str):
            raise _Bad()
        return value
    if hasattr(value, "item"):   # a NumPy scalar
        value = value.item()
    if base == "Bool":
        if not isinstance(value, (bool, int)) or value not in (0, 1):
            raise _Bad()
        return bool(value)
    if ref is not None:
        return _enum(ref, value)
    if isinstance(value, (bool, str, bytes)) or value is None:
        raise _Bad()
    number = float(value)
    if not math.isfinite(number):
        raise _Bad("it must be finite")
    if base == "Double" or (base == "Float" and abs(number) <= _FLOAT32_MAX):
        return number
    if base == "Float":
        raise _Bad("it is too large")
    if number != int(value):
        raise _Bad()
    lo, hi = _INT_RANGES[base]
    if not lo <= int(value) <= hi:
        raise _Bad(f"must be {lo} to {hi}")
    return int(value)


def _enum(ref: str, value) -> int:
    values = ENUMS[ref][1]
    if value is None:
        value = "None"   # share_x=None, marker_style=None
    if isinstance(value, int):
        if value in values.values():
            return int(value)
        raise _Bad()
    if not isinstance(value, str):
        raise _Bad()

    def plain(text):
        return "".join(c for c in text.lower() if c not in " -_")

    key = plain(value)
    for name, number in values.items():
        if key and plain(name) == key:
            return number
    # The short forms the named setters take.
    from . import _axes, _series, _style

    if ref == "LineStyle":
        return _series._LINE_STYLE_IDS[_style.normalize_linestyle(value)]
    if ref == "MarkerStyle":
        return _series._MARKER_STYLE_IDS[_style.normalize_marker(value)]
    if ref == "ScaleType":
        return _axes.scale_to_wire(value)
    if ref == "DrawStyle":
        return _series.parse_drawstyle(value)
    if ref == "DenseLineMode":
        return _series.parse_dense_mode(value)
    raise _Bad()


def _color(value) -> dict:
    from ._colors import to_rgba

    if isinstance(value, dict):
        value = [value["r"], value["g"], value["b"], value.get("a", 1.0)]
    rgba = to_rgba(value)
    if not all(0.0 <= c <= 1.0 for c in rgba):
        raise _Bad("colour components are 0 to 1")
    return dict(zip("rgba", rgba))


def _color_source(value) -> tuple:
    """A series colour: letters and "C<n>" stay theme-aware, as in the easy API."""
    from ._colors import palette_index
    from ._easy import _color_letter

    letter = _color_letter(value)
    if letter is not None:
        return "LetterColor", {"letter": ord(letter)}
    slot = palette_index(value)
    if slot is not None:
        return "PaletteColor", {"slot": slot}
    return "ExplicitColor", {"rgba": _color(value)}


def _struct(ref: str, value) -> dict:
    fields = sorted(OBJECTS[ref][3], key=lambda f: f[1])
    names = [f[0] for f in fields]
    if isinstance(value, dict):
        if set(value) != set(names):
            raise _Bad("its keys are " + ", ".join(names))
        parts = [value[n] for n in names]
    elif len(names) == 1:
        parts = [value]
    else:
        parts = list(value)
        if len(parts) != len(names):
            raise _Bad(f"{len(names)} values are needed")
    out = {f[0]: _convert(f[3], f[4], f[5], v) for f, v in zip(fields, parts)}
    if ref == "Range" and not out["lower"] < out["upper"]:
        raise _Bad("lower must be less than upper")
    return out


def _table(ref: str, value) -> dict:
    if not isinstance(value, dict):
        raise _Bad("a dict is needed")
    fields = {n: f for n, f in _FIELDS[ref].items() if f[3] != "UType"}
    unknown = [k for k in value if k not in fields]
    if unknown:
        raise _Bad(f"no key {unknown[0]!r}; its keys are " + ", ".join(fields))
    out = {k: _convert(*fields[k][3:6], v) for k, v in value.items()}
    if ref == "Ticks" and out.get("labels") \
            and len(out["labels"]) != len(out.get("positions") or []):
        raise _Bad("labels are one per position")
    return out
