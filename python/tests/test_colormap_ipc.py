"""Series colormaps from Python: ``Series.set_colormap`` / ``set_colormap_range``
and ``surf(cmap=..., vmin=..., vmax=...)`` send REQ_SET_PROPERTIES changes
("colormap", "colormap_reversed", "colormap_range") on the series type's own
state table (SurfaceState here).

No backend needed: the session is replaced by a fake that records requests.
The C++ side (daemon model, SET_SERIES_COLORMAP, window) is covered by
tests/unit/test_series_style_transport.cpp.
"""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P  # noqa: E402
from spectra._series import Series  # noqa: E402
from tests.doc_decode import RecordingSession  # noqa: E402


class _NamedCmap:
    name = "magma"


def test_colormap_by_name_and_object():
    sess = RecordingSession()
    s = Series(sess, 7, 3, "surface", "s")
    s.set_colormap("RdBu_r")
    s.set_colormap(_NamedCmap())
    c0, c1 = sess.changes
    assert (c0["node"], c0["index"], c0["table"]) == (
        P.NODE_SERIES_KIND, 3, "SurfaceState")
    assert c0["values"] == {"colormap": ("BuiltinColormap", {"type": "RdBu"}),
                            "colormap_reversed": True}
    assert c1["values"] == {"colormap": ("BuiltinColormap", {"type": "Magma"}),
                            "colormap_reversed": False}


def test_colormap_from_colours():
    sess = RecordingSession()
    s = Series(sess, 7, 0, "surface", "s")
    s.set_colormap(["#ff0000", (0.0, 0.0, 1.0), "#00ff0080"])
    member, table = sess.changes[0]["values"]["colormap"]
    assert member == "CustomColormap"
    assert [v for c in table["colors"] for v in (c["r"], c["g"], c["b"], c["a"])] \
        == pytest.approx(
            [1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 128 / 255], abs=1e-3
        )
    with pytest.raises(ValueError):
        s.set_colormap([])
    with pytest.raises(ValueError):
        s.set_colormap(["not-a-colour"])


def test_colormap_range():
    sess = RecordingSession()
    s = Series(sess, 7, 1, "surface", "s")
    s.set_colormap_range(-2, 3)
    s.set_colormap_range()
    c0, c1 = sess.changes
    assert c0["values"] == {"colormap_range": {"lower": -2.0, "upper": 3.0}}
    assert c1["values"] == {"colormap_range": None}
    with pytest.raises(ValueError):
        s.set_colormap_range(1, None)
    with pytest.raises(ValueError):
        s.set_colormap_range(2, 1)
