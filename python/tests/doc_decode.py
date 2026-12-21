"""Decode the FlatBuffers requests the Spectra client sends, for test fakes.

The inverse of spectra._doc_encode: decode_state reads a node state table
written from the _doc_schema data; decode_set_properties / change_values read
REQ_SET_PROPERTIES; decode_request reads the dedicated requests.  Values come
back in the form _doc_encode accepts (enum values as names, structs and tables
as dicts, unions as (member, dict), strings as str).
"""

import flatbuffers
import flatbuffers.encode
import flatbuffers.number_types as _nt
import flatbuffers.packer  # noqa: F401  (encode.Get needs flatbuffers.packer.*)
import flatbuffers.table

from spectra import _codec_fb
from spectra._doc_schema import ENUMS, OBJECTS
from spectra._fb_generated.spectra.ipc.fb.ReqAddAnnotationPayload import ReqAddAnnotationPayload
from spectra._fb_generated.spectra.ipc.fb.ReqAddKnobPayload import ReqAddKnobPayload
from spectra._fb_generated.spectra.ipc.fb.ReqApplyStylePayload import ReqApplyStylePayload
from spectra._fb_generated.spectra.ipc.fb.ReqClearAnnotationsPayload import ReqClearAnnotationsPayload
from spectra._fb_generated.spectra.ipc.fb.ReqSetColorValuesPayload import ReqSetColorValuesPayload
from spectra._fb_generated.spectra.ipc.fb.ReqSetPropertiesPayload import ReqSetPropertiesPayload
from spectra._fb_generated.spectra.ipc.fb.ReqSetSamplesPayload import ReqSetSamplesPayload
from spectra._protocol import (
    REQ_ADD_ANNOTATION,
    REQ_ADD_KNOB,
    REQ_APPLY_STYLE,
    REQ_CLEAR_ANNOTATIONS,
    REQ_SET_COLOR_VALUES,
    REQ_SET_PROPERTIES,
    REQ_SET_SAMPLES,
)

# base type -> flags class (size and packer come with the flags)
_FLAGS = {
    "Bool": _nt.BoolFlags,
    "Byte": _nt.Int8Flags,
    "UByte": _nt.Uint8Flags,
    "UType": _nt.Uint8Flags,
    "Short": _nt.Int16Flags,
    "UShort": _nt.Uint16Flags,
    "Int": _nt.Int32Flags,
    "UInt": _nt.Uint32Flags,
    "Long": _nt.Int64Flags,
    "ULong": _nt.Uint64Flags,
    "Float": _nt.Float32Flags,
    "Double": _nt.Float64Flags,
}

_NAMES = {}  # enum name -> {value: value name}


def _enum_names(ref):
    if ref not in _NAMES:
        _NAMES[ref] = {v: n for n, v in ENUMS[ref][1].items()}
    return _NAMES[ref]


def _scalar(tab, pos, base, ref):
    """A scalar at absolute @p pos; an enum ref turns a known value into its name."""
    value = tab.Get(_FLAGS[base], pos)
    if ref is not None and not ENUMS[ref][0]:
        return _enum_names(ref).get(value, value)
    return value


def _struct(name, tab, pos):
    """A struct at absolute @p pos: every field is present, never absent."""
    out = {}
    for fname, _slot, off, base, _el, ref in OBJECTS[name][3]:
        if base == "Obj":
            out[fname] = _struct(ref, tab, pos + off)
        else:
            out[fname] = _scalar(tab, pos + off, base, ref)
    return out


def _vector(tab, o, el, ref):
    start = tab.Vector(o)
    n = tab.VectorLen(o)
    if el == "String":
        return [tab.String(start + 4 * i).decode("utf-8") for i in range(n)]
    if el == "Obj":
        if OBJECTS[ref][0]:  # a vector of structs: inline, fixed size
            size = OBJECTS[ref][2]
            return [_struct(ref, tab, start + i * size) for i in range(n)]
        return [_table(ref, flatbuffers.table.Table(tab.Bytes, tab.Indirect(start + 4 * i)))
                for i in range(n)]
    size = _FLAGS[el].bytewidth
    return [_scalar(tab, start + i * size, el, ref) for i in range(n)]


def _union(tab, slot, o, ref):
    """A union at relative @p o: its member name, plus the member table's dict."""
    toff = tab.Offset(4 + 2 * (slot - 1))  # the type byte lives in slot - 1
    if toff == 0:
        return None
    member = ENUMS[ref][2][tab.Get(_nt.Uint8Flags, toff + tab.Pos)]
    sub = flatbuffers.table.Table(tab.Bytes, 0)
    tab.Union(sub, o)
    return member, _table(member, sub)


def _table(name, tab):
    """A table at @p tab.Pos: {field name: value} for the fields present."""
    out = {}
    for fname, slot, voff, base, el, ref in OBJECTS[name][3]:
        o = tab.Offset(voff)
        if o == 0 or base == "UType":  # a union's type comes with its value
            continue
        pos = o + tab.Pos
        if base == "String":
            out[fname] = tab.String(pos).decode("utf-8")
        elif base == "Vector":
            out[fname] = _vector(tab, o, el, ref)
        elif base == "Union":
            out[fname] = _union(tab, slot, o, ref)
        elif base == "Obj":
            if OBJECTS[ref][0]:  # a struct field is stored inline
                out[fname] = _struct(ref, tab, pos)
            else:  # a table field is an indirect pointer
                sub = flatbuffers.table.Table(tab.Bytes, 0)
                tab.Union(sub, o)
                out[fname] = _table(ref, sub)
        else:
            out[fname] = _scalar(tab, pos, base, ref)
    return out


def decode_state(table: str, buf: bytes) -> dict:
    """Decode a buffer of node state @p table (_doc_encode.encode_state's output)."""
    root = flatbuffers.encode.Get(flatbuffers.packer.uoffset, buf, 0)
    return _table(table, flatbuffers.table.Table(buf, root))


def decode_set_properties(payload: bytes) -> list:
    """Decode a REQ_SET_PROPERTIES payload: one dict per change.

    state is the change's raw state buffer; see change_values for its values.
    """
    root = ReqSetPropertiesPayload.GetRootAs(bytearray(_codec_fb._strip(payload)), 0)
    out = []
    for i in range(root.ChangesLength()):
        ch = root.Changes(i)
        out.append({
            "figure_id": ch.FigureId(),
            "node": ch.Node(),
            "index": ch.Index(),
            "annotation": ch.Annotation(),
            "props": [ch.Props(j) for j in range(ch.PropsLength())],
            "state": bytes(ch.State(j) for j in range(ch.StateLength())),
        })
    return out


def change_values(table: str, change: dict) -> dict:
    """{property name: value} for a change's prop IDs; None where the state
    leaves the property absent ("unset", e.g. automatic limits)."""
    state = decode_state(table, change["state"])
    names = {f[1]: f[0] for f in OBJECTS[table][3]}
    return {names[p]: state.get(names[p]) for p in change["props"]}


def decode_document(doc: bytes) -> dict:
    """Decode a FigureDoc buffer (Session._get_document, STATE_DOCUMENT,
    .spectra files) into {"figure": FigureState values, "grid_rows",
    "grid_cols", "axes": [AxesEntry], "series": [SeriesEntry]}.  An entry's
    union is (member table, values), e.g. entry["kind"] == ("LineState", {...});
    grid_rows / grid_cols and the entries' cell, twin_of and axes come with
    their schema defaults when absent."""
    buf = bytes(doc)
    tab = flatbuffers.table.Table(buf, flatbuffers.encode.Get(flatbuffers.packer.uoffset, buf, 0))

    def field(voffset):
        o = tab.Offset(voffset)
        return o, (o + tab.Pos if o else 0)

    def entries(voffset, name, defaults):
        o, _ = field(voffset)
        if not o:
            return []
        out = []
        for e in _vector(tab, o, "Obj", name):
            out.append({**defaults, **e})
        return out

    figure = {}
    o, _ = field(4)
    if o:
        sub = flatbuffers.table.Table(buf, 0)
        tab.Union(sub, o)
        figure = _table("FigureState", sub)
    o_rows, rows = field(6)
    o_cols, cols = field(8)
    return {
        "figure": figure,
        "grid_rows": tab.Get(_nt.Int32Flags, rows) if o_rows else 1,
        "grid_cols": tab.Get(_nt.Int32Flags, cols) if o_cols else 1,
        "axes": entries(10, "AxesEntry", {"cell": -1, "twin_of": -1}),
        "series": entries(12, "SeriesEntry", {"axes": 0}),
    }


def decode_samples(block: bytes) -> dict:
    """Decode one SeriesData buffer (a Session._get_document samples block):
    {"x_offset", "y_offset", "samples": (member table, values)} for the
    fields present."""
    return decode_state("SeriesData", block)


def decode_request(msg_type: int, payload: bytes) -> dict:
    """Decode a dedicated request's payload (see spectra._protocol's REQ_*)."""
    if msg_type == REQ_SET_PROPERTIES:
        return {"changes": decode_set_properties(payload)}
    buf = bytearray(_codec_fb._strip(payload))
    if msg_type == REQ_SET_COLOR_VALUES:
        t = ReqSetColorValuesPayload.GetRootAs(buf, 0)
        return {"figure_id": t.FigureId(), "series_index": t.SeriesIndex(),
                "values": [t.Values(j) for j in range(t.ValuesLength())]}
    if msg_type == REQ_APPLY_STYLE:
        t = ReqApplyStylePayload.GetRootAs(buf, 0)
        return {"figure_id": t.FigureId(), "style": t.Style().decode("utf-8")}
    if msg_type == REQ_ADD_ANNOTATION:
        t = ReqAddAnnotationPayload.GetRootAs(buf, 0)
        props = [t.Props(j) for j in range(t.PropsLength())]
        state = bytes(t.State(j) for j in range(t.StateLength()))
        return {"figure_id": t.FigureId(), "axes_index": t.AxesIndex(),
                "props": props, "state": state,
                "values": change_values("AnnotationState", {"props": props, "state": state})}
    if msg_type == REQ_CLEAR_ANNOTATIONS:
        t = ReqClearAnnotationsPayload.GetRootAs(buf, 0)
        return {"figure_id": t.FigureId(), "axes_index": t.AxesIndex()}
    if msg_type == REQ_SET_SAMPLES:
        t = ReqSetSamplesPayload.GetRootAs(buf, 0)
        return {"figure_id": t.FigureId(), "series_index": t.SeriesIndex(),
                "chunk_index": t.ChunkIndex(), "chunk_count": t.ChunkCount(),
                "total_size": t.TotalSize(),
                "samples": bytes(t.Samples(j) for j in range(t.SamplesLength()))}
    if msg_type == REQ_ADD_KNOB:
        t = ReqAddKnobPayload.GetRootAs(buf, 0)
        return {"figure_id": t.FigureId(), "name": t.Name().decode("utf-8"),
                "value": t.Value(), "lower": t.Lower(), "upper": t.Upper()}
    raise ValueError("no FlatBuffers decoder for request type 0x%04X" % msg_type)


class RecordingSession:
    """A session for tests without a backend.  The setters' requests are
    encoded as for a backend, then decoded and recorded.

    changes: one dict per REQ_SET_PROPERTIES change, in order: figure_id,
    node, index, annotation, props, table and values (change_values of the
    change, read back from the wire).  requests: (msg_type, decoded) for every
    request: decode_request's dict for the dedicated ones, the list of
    decoded changes for REQ_SET_PROPERTIES, the raw payload otherwise.
    Override reply() to answer other requests.
    """

    def __init__(self):
        self.requests = []
        self.changes = []
        self._tables = []

    def _set_properties(self, figure_id, node, index, table, values, annotation=0):
        from spectra._session import Session

        self._tables = [table]
        Session._set_properties(self, figure_id, node, index, table, values, annotation)

    def _set_properties_batch(self, changes):
        from spectra._session import Session

        self._tables = [c[3] for c in changes]
        Session._set_properties_batch(self, changes)

    def _add_knob(self, figure_id, name, value, lower, upper):
        from spectra._session import Session

        Session._add_knob(self, figure_id, name, value, lower, upper)

    def _request(self, msg_type, payload=b""):
        if msg_type == REQ_SET_PROPERTIES:
            decoded = decode_set_properties(payload)
            assert len(decoded) == len(self._tables)
            for change, table in zip(decoded, self._tables):
                change = dict(change, table=table, values=change_values(table, change))
                del change["state"]
                self.changes.append(change)
            self._tables = []
        else:
            try:
                decoded = decode_request(msg_type, payload)
            except ValueError:
                decoded = payload
        self.requests.append((msg_type, decoded))
        return self.reply(msg_type, payload)

    def reply(self, msg_type, payload):
        """The reply to a request: an empty one."""
        return {"payload": b""}

    def of_type(self, msg_type):
        """The decoded requests of @p msg_type, in order."""
        return [d for t, d in self.requests if t == msg_type]
