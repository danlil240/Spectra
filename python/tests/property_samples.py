"""A value for every property of the document state schema, for the set() tests.

sample(table, name) is (what a caller gives set(), what doc_decode reads back
for it); it differs from the property's default.
"""

from spectra._doc_schema import ENUMS, OBJECTS, PROPERTIES

# Properties whose C++ side takes only some strings.
_STRINGS = {"style_name": "paper"}


def _struct(ref):
    """0.25, 0.5, ... for the fields in slot order."""
    names = [f[0] for f in sorted(OBJECTS[ref][3], key=lambda f: f[1])]
    values = [0.25 * (i + 1) for i in range(len(names))]
    return (tuple(values) if len(values) > 1 else values[0]), dict(zip(names, values))


def _of(name, base, el, ref, default, bounds, i=0):
    if base == "Bool":
        return (not default,) * 2
    if base == "String":
        text = _STRINGS.get(name, name)
        return text, text
    if base == "Vector":
        one = [_of(name + str(k), el, None, ref, None, None, k) for k in range(2)]
        return [v[0] for v in one], [v[1] for v in one]
    if base == "Union":
        return {
            "ColorSource": ("r", ("LetterColor", {"letter": ord("r")})),
            "ColormapSource": ("plasma", ("BuiltinColormap", {"type": "Plasma"})),
        }[ref]
    if base == "Obj":
        if OBJECTS[ref][0]:
            return _struct(ref)
        pairs = {f[0]: _of(f[0], f[3], f[4], f[5], None, None)
                 for f in OBJECTS[ref][3] if f[3] != "UType"}
        return {k: v[0] for k, v in pairs.items()}, {k: v[1] for k, v in pairs.items()}
    if ref is not None:
        other = next(v for v in ENUMS[ref][1] if v != default)
        return other, other
    lo, hi = bounds or (float("-inf"), float("inf"))
    # Different values in a list: the C++ side drops a repeated level.
    value = (default or 0) + (1.5 if base in ("Float", "Double") else 1) + i
    if not lo <= value <= hi:
        value = (lo + hi) / 2 if base in ("Float", "Double") else lo
    assert value != default
    return value, value


def sample(table, name):
    _n, _slot, _off, base, el, ref = next(f for f in OBJECTS[table][3] if f[0] == name)
    _type, default, bounds, _note = PROPERTIES[table][name]
    return _of(name, base, el, ref, default, bounds)


def same(got, want):
    """Equal, with numbers compared at float32 precision."""
    if isinstance(want, dict):
        return isinstance(got, dict) and got.keys() == want.keys() \
            and all(same(got[k], want[k]) for k in want)
    if isinstance(want, (list, tuple)):
        return isinstance(got, (list, tuple)) and len(got) == len(want) and all(same(g, w) for g, w in zip(got, want))
    if isinstance(want, float):
        return abs(got - want) <= 1e-6 * max(1.0, abs(want))
    return got == want
