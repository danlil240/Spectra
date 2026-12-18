"""Node state tables for REQ_SET_PROPERTIES (protocol 1.2).

A request names a node of a figure (the figure, an axes, a series, the series
type's own table or an annotation), the IDs of the properties to set, and a
buffer of the node's state table that holds their values.  The tables are
those of src/doc/schema/doc_state.fbs; ``_doc_schema`` is that schema as data
(generated, see tools/generate_doc_state.py), so this module writes any field
of it: scalars, enums, strings, structs, unions, tables and vectors.

Values:
  scalar / enum   a number, a bool, or an enum value's name
  string          str
  struct          a dict of its fields, or a tuple in field order
  table           a dict of its fields
  union           (member table name, dict of its fields)
  vector          a list of the element values
  None            for a string, struct, table, union or vector: the property
                  is set to absent (its ID is sent, the field is not written),
                  e.g. automatic ticks or limits
"""

from typing import Dict, Iterable, List, Tuple

import flatbuffers

from ._doc_schema import ENUMS, NODES, OBJECTS

# base type -> (size in bytes, Builder.Prepend method)
_SCALARS = {
    "Bool": (1, "PrependBool"),
    "Byte": (1, "PrependInt8"),
    "UByte": (1, "PrependUint8"),
    "UType": (1, "PrependUint8"),
    "Short": (2, "PrependInt16"),
    "UShort": (2, "PrependUint16"),
    "Int": (4, "PrependInt32"),
    "UInt": (4, "PrependUint32"),
    "Long": (8, "PrependInt64"),
    "ULong": (8, "PrependUint64"),
    "Float": (4, "PrependFloat32"),
    "Double": (8, "PrependFloat64"),
}


class DocStateError(ValueError):
    """A value the schema has no place for."""


def _fields(table: str) -> Dict[str, tuple]:
    try:
        return {f[0]: f for f in OBJECTS[table][3]}
    except KeyError:
        raise DocStateError("no table %r in the document state schema" % table) from None


def _scalar(base: str, ref, value):
    if ref is not None and isinstance(value, str):
        is_union, values, _ = ENUMS[ref]
        if value not in values:
            raise DocStateError("%s has no value %r" % (ref, value))
        return values[value]
    if base == "Bool":
        return bool(value)
    if base in ("Float", "Double"):
        return float(value)
    return int(value)


def _write_struct(builder: flatbuffers.Builder, name: str, value) -> None:
    is_struct, minalign, bytesize, fields = OBJECTS[name]
    if not is_struct:
        raise DocStateError("%s is not a struct" % name)
    if not isinstance(value, dict):
        ordered = sorted(fields, key=lambda f: f[1])
        value = dict(zip((f[0] for f in ordered), value))
    builder.Prep(minalign, bytesize)
    end = bytesize
    for fname, _slot, offset, base, _el, ref in sorted(fields, key=lambda f: -f[2]):
        if base == "Obj":
            inner = OBJECTS[ref]
            size = inner[2]
        else:
            size = _SCALARS[base][0]
        if end - (offset + size):
            builder.Pad(end - (offset + size))
        v = value.get(fname, 0)
        if base == "Obj":
            _write_struct(builder, ref, v)
        else:
            getattr(builder, _SCALARS[base][1])(_scalar(base, ref, v))
        end = offset
    if end:
        builder.Pad(end)


def _vector(builder: flatbuffers.Builder, el: str, ref, values: list) -> int:
    if el == "String":
        offs = [builder.CreateString(str(v)) for v in values]
        builder.StartVector(4, len(offs), 4)
        for o in reversed(offs):
            builder.PrependUOffsetTRelative(o)
        return builder.EndVector()
    if el == "Obj":
        is_struct, minalign, bytesize, _ = OBJECTS[ref]
        if is_struct:
            builder.StartVector(bytesize, len(values), minalign)
            for v in reversed(values):
                _write_struct(builder, ref, v)
            return builder.EndVector()
        offs = [_table(builder, ref, v) for v in values]
        builder.StartVector(4, len(offs), 4)
        for o in reversed(offs):
            builder.PrependUOffsetTRelative(o)
        return builder.EndVector()
    if el in _SCALARS:
        size, prepend = _SCALARS[el]
        builder.StartVector(size, len(values), size)
        for v in reversed(values):
            getattr(builder, prepend)(_scalar(el, ref, v))
        return builder.EndVector()
    raise DocStateError("vectors of %s are not supported" % el)


def _table(builder: flatbuffers.Builder, name: str, values: dict) -> int:
    fields = _fields(name)
    if OBJECTS[name][0]:
        raise DocStateError("%s is a struct, not a table" % name)
    # Offsets of strings, tables, unions and vectors come first: a table
    # cannot be built while another is open.
    offsets = {}
    union_types = {}
    for key, value in values.items():
        if key not in fields:
            raise DocStateError("%s has no field %r" % (name, key))
        _n, slot, _o, base, el, ref = fields[key]
        if value is None:
            if base not in ("String", "Vector", "Union", "Obj"):
                raise DocStateError("%s.%s is a scalar: it cannot be absent" % (name, key))
            continue
        if base == "String":
            offsets[key] = builder.CreateString(str(value))
        elif base == "Vector":
            offsets[key] = _vector(builder, el, ref, list(value))
        elif base == "Union":
            member, member_values = value
            _, enum_values, members = ENUMS[ref]
            if member not in enum_values or enum_values[member] not in members:
                raise DocStateError("%s has no member %r" % (ref, member))
            offsets[key] = _table(builder, member, member_values)
            union_types[slot - 1] = enum_values[member]
        elif base == "Obj" and not OBJECTS[ref][0]:
            offsets[key] = _table(builder, ref, value)

    builder.StartObject(max([f[1] for f in fields.values()] + [0]) + 1)
    for key, value in values.items():
        _n, slot, _o, base, el, ref = fields[key]
        if value is None:
            continue
        if key in offsets:
            builder.PrependUOffsetTRelativeSlot(slot, offsets[key], 0)
        elif base == "Obj":
            _write_struct(builder, ref, value)
            builder.PrependStructSlot(slot, builder.Offset(), 0)
        else:
            # Written even when it equals the default, as the C++ writer does.
            getattr(builder, _SCALARS[base][1])(_scalar(base, ref, value))
            builder.Slot(slot)
    for slot, value in union_types.items():
        builder.PrependUint8(value)
        builder.Slot(slot)
    return builder.EndObject()


def encode_state(table: str, values: dict) -> bytes:
    """A buffer of node state @p table that holds @p values."""
    if table not in NODES and table not in OBJECTS:
        raise DocStateError("no table %r in the document state schema" % table)
    builder = flatbuffers.Builder(256)
    builder.Finish(_table(builder, table, values))
    return bytes(builder.Output())


def prop_ids(table: str, names: Iterable[str]) -> List[int]:
    """The property IDs (field slots) of @p names in node table @p table."""
    if table not in NODES:
        raise DocStateError("%r is not a node state table" % table)
    fields = _fields(table)
    out = []
    for n in names:
        if n not in fields:
            raise DocStateError("%s has no property %r" % (table, n))
        out.append(fields[n][1])
    return out


def state_and_ids(table: str, values: dict) -> Tuple[List[int], bytes]:
    """The IDs of @p values' properties and a buffer of them."""
    return prop_ids(table, values.keys()), encode_state(table, values)
