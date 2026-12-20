"""Round trips through the real encoders: tests/doc_decode.py decodes what
spectra._codec and spectra._doc_encode write, with no backend involved."""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _codec  # noqa: E402
from spectra import _codec_fb  # noqa: E402
from spectra._doc_encode import encode_state, prop_ids, state_and_ids  # noqa: E402
from spectra._protocol import (  # noqa: E402
    NODE_AXES,
    NODE_SERIES,
    REQ_ADD_ANNOTATION,
    REQ_ADD_KNOB,
    REQ_APPLY_STYLE,
    REQ_CLEAR_ANNOTATIONS,
    REQ_SET_COLOR_VALUES,
    REQ_SET_PROPERTIES,
    REQ_SET_SAMPLES,
)
from tests.doc_decode import (  # noqa: E402
    change_values,
    decode_document,
    decode_request,
    decode_samples,
    decode_set_properties,
    decode_state,
)


def test_decode_document_and_samples():
    import flatbuffers

    from spectra import _doc_encode

    b = flatbuffers.Builder(256)
    axes = [_doc_encode._table(b, "AxesEntry", {
        "axes": ("AxesState", {"title": "top", "grid": True}), "cell": 0,
        "annotations": [{"text": "note", "x": 1.0}],
    }), _doc_encode._table(b, "AxesEntry", {"axes": ("Axes3DState", {"zlabel": "z"})})]
    series = [_doc_encode._table(b, "SeriesEntry", {
        "axes": 1, "series": {"label": "s"}, "kind": ("LineState", {"width": 2.0}),
    })]
    figure = _doc_encode._table(b, "FigureState", {"tab_title": "fig"})

    def vec(offs):
        b.StartVector(4, len(offs), 4)
        for o in reversed(offs):
            b.PrependUOffsetTRelative(o)
        return b.EndVector()

    axes_vec, series_vec = vec(axes), vec(series)
    b.StartObject(5)
    b.PrependUOffsetTRelativeSlot(0, figure, 0)
    b.PrependInt32Slot(2, 2, 1)  # grid_cols = 2; grid_rows stays absent
    b.PrependUOffsetTRelativeSlot(3, axes_vec, 0)
    b.PrependUOffsetTRelativeSlot(4, series_vec, 0)
    b.Finish(b.EndObject())

    got = decode_document(bytes(b.Output()))
    assert got["figure"] == {"tab_title": "fig"}
    assert (got["grid_rows"], got["grid_cols"]) == (1, 2)
    assert got["axes"][0] == {
        "axes": ("AxesState", {"title": "top", "grid": True}), "cell": 0, "twin_of": -1,
        "annotations": [{"text": "note", "x": 1.0}],
    }
    assert got["axes"][1] == {"axes": ("Axes3DState", {"zlabel": "z"}), "cell": -1, "twin_of": -1}
    assert got["series"] == [{
        "axes": 1, "series": {"label": "s"}, "kind": ("LineState", {"width": 2.0}),
    }]

    block = encode_state("SeriesData", {
        "y_offset": 5.0, "samples": ("LineData", {"x": [0.0, 1.0], "y": [2.0, 3.0]}),
    })
    assert decode_samples(block) == {
        "y_offset": 5.0, "samples": ("LineData", {"x": [0.0, 1.0], "y": [2.0, 3.0]}),
    }


def test_decode_state_scalars_struct_and_absent():
    buf = encode_state("AxesState", {
        "title": "hello",
        "x_limits": {"lower": -1.0, "upper": 2.0},  # the Limits struct
        "grid": True,
        "y_limits": None,  # sent as an ID, absent from the buffer
    })
    got = decode_state("AxesState", buf)
    assert got["title"] == "hello"
    assert got["x_limits"] == {"lower": -1.0, "upper": 2.0}
    assert got["grid"] is True
    assert "y_limits" not in got


def test_decode_state_enum_name_and_union():
    got = decode_state("SeriesState", encode_state("SeriesState", {
        "line_style": "Dashed",
        "color": ("ExplicitColor", {"rgba": {"r": 1.0, "g": 0.5, "b": 0.0, "a": 1.0}}),
    }))
    assert got["line_style"] == "Dashed"
    assert got["color"] == ("ExplicitColor",
                            {"rgba": {"r": 1.0, "g": 0.5, "b": 0.0, "a": 1.0}})


def test_decode_state_vectors():
    got = decode_state("Ticks", encode_state("Ticks", {
        "positions": [1.0, 2.5], "labels": ["a", "b"],
    }))
    assert got["positions"] == [1.0, 2.5]
    assert got["labels"] == ["a", "b"]
    # a node table with a vector of tables, whose member holds a nested struct
    got = decode_state("ShapesState", encode_state("ShapesState", {
        "shapes": [{"type": "Circle", "params": {"p0": 1.0}, "poly_x": [0.0, 1.0]}],
    }))
    assert got["shapes"] == [{"type": "Circle",
                              "params": {"p0": 1.0, "p1": 0.0, "p2": 0.0, "p3": 0.0},
                              "poly_x": [0.0, 1.0]}]
    # a vector of structs, inline in the buffer
    got = decode_state("CustomColormap", encode_state("CustomColormap", {
        "colors": [{"r": 1.0, "g": 0.0, "b": 0.0, "a": 1.0},
                   {"r": 0.0, "g": 1.0, "b": 0.0, "a": 0.5}],
    }))
    assert got["colors"] == [{"r": 1.0, "g": 0.0, "b": 0.0, "a": 1.0},
                             {"r": 0.0, "g": 1.0, "b": 0.0, "a": 0.5}]


def test_decode_state_annotation():
    got = decode_state("AnnotationState", encode_state("AnnotationState", {
        "x": 1.5, "y": -2.25, "text": "hi",
        "color": {"r": 1.0, "g": 0.0, "b": 0.0, "a": 1.0},
        "halign": "Right", "visible": True,
    }))
    assert got["x"] == 1.5 and got["y"] == -2.25
    assert got["text"] == "hi"
    assert got["color"] == {"r": 1.0, "g": 0.0, "b": 0.0, "a": 1.0}
    assert got["halign"] == "Right"
    assert got["visible"] is True


def test_decode_set_properties_batch_and_change_values():
    state1 = encode_state("AxesState", {"title": "T", "grid": False})
    state2 = encode_state("AxesState", {"y_limits": None})
    props1 = prop_ids("AxesState", ["title", "grid"])
    payload = _codec.encode_req_set_properties_batch([
        (7, NODE_AXES, 0, 0, props1, state1),
        (7, NODE_AXES, 2, 0, prop_ids("AxesState", ["y_limits"]), state2),
    ])
    changes = decode_set_properties(payload)
    assert len(changes) == 2
    c0, c1 = changes
    assert (c0["figure_id"], c0["node"], c0["index"], c0["annotation"]) == (7, NODE_AXES, 0, 0)
    assert c0["props"] == props1 == [0, 11]
    assert c0["state"] == state1
    assert c1["index"] == 2 and c1["props"] == [4] and c1["state"] == state2
    assert change_values("AxesState", c0) == {"title": "T", "grid": False}
    assert change_values("AxesState", c1) == {"y_limits": None}


def test_decode_request_dedicated():
    p = _codec.encode_req_set_color_values(3, 1, [0.5, 0.25])
    assert decode_request(REQ_SET_COLOR_VALUES, p) == {
        "figure_id": 3, "series_index": 1, "values": [0.5, 0.25]}
    p = _codec.encode_req_apply_style(3, "dark")
    assert decode_request(REQ_APPLY_STYLE, p) == {"figure_id": 3, "style": "dark"}
    props, state = state_and_ids("AnnotationState", {"x": 1.5, "text": "hi"})
    got = decode_request(REQ_ADD_ANNOTATION, _codec.encode_req_add_annotation(3, 0, props, state))
    assert (got["figure_id"], got["axes_index"]) == (3, 0)
    assert got["props"] == props and got["state"] == state
    assert got["values"] == {"x": 1.5, "text": "hi"}
    p = _codec.encode_req_clear_annotations(3, 0)
    assert decode_request(REQ_CLEAR_ANNOTATIONS, p) == {"figure_id": 3, "axes_index": 0}
    p = _codec_fb.encode_fb_req_set_samples(3, 1, b"\x01\x02\x03\x04",
                                           chunk_index=0, chunk_count=1, total_size=4)
    assert decode_request(REQ_SET_SAMPLES, p) == {
        "figure_id": 3, "series_index": 1, "chunk_index": 0, "chunk_count": 1,
        "total_size": 4, "samples": b"\x01\x02\x03\x04"}
    p = _codec.encode_req_add_knob(3, "gain", 0.5, 0.0, 1.0)
    assert decode_request(REQ_ADD_KNOB, p) == {
        "figure_id": 3, "name": "gain", "value": 0.5, "lower": 0.0, "upper": 1.0}
    with pytest.raises(ValueError):
        decode_request(0x9999, b"\x01\x00\x00\x00\x00\x00\x00\x00")


def test_decode_request_set_properties():
    payload = _codec.encode_req_set_properties(
        5, NODE_SERIES, 1, prop_ids("SeriesState", ["label"]),
        encode_state("SeriesState", {"label": "s"}))
    got = decode_request(REQ_SET_PROPERTIES, payload)
    assert len(got["changes"]) == 1
    c = got["changes"][0]
    assert (c["figure_id"], c["node"], c["index"]) == (5, NODE_SERIES, 1)
    assert change_values("SeriesState", c) == {"label": "s"}