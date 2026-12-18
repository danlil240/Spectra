"""3D styles from Python: depth shade, surface edges / floor contours and the
3D light (mode, direction, fog) are sent as REQ_SET_PROPERTIES changes on the
3D state tables (Scatter3DState / Line3DState, SurfaceState, Axes3DState).

No backend needed: the session is replaced by a RecordingSession fake that
records the encoded requests.  The C++ side (daemon model, diff ops, window)
is covered by tests/unit/test_series_style_transport.cpp.
"""

import math
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P  # noqa: E402
from spectra._axes import Axes  # noqa: E402
from spectra._series import Series  # noqa: E402
from tests.doc_decode import RecordingSession  # noqa: E402


def test_series_3d_styles():
    sess = RecordingSession()
    s = Series(sess, 7, 2, "surface", "s")
    # depth shade belongs to the 3D line / scatter kinds, not to surface.
    shade = Series(sess, 7, 2, "line3d", "l")
    shade.set_depth_shade(False)
    s.set_show_edges()
    s.set_contour_projection(True, 12)
    s.set_contour_projection(False)
    checks = [(c["node"], c["index"], c["table"], c["values"]) for c in sess.changes]
    assert checks[0] == (P.NODE_SERIES_KIND, 2, "Line3DState", {"depth_shade": False})
    assert checks[1] == (P.NODE_SERIES_KIND, 2, "SurfaceState", {"show_edges": True})
    assert checks[2] == (P.NODE_SERIES_KIND, 2, "SurfaceState",
                         {"contour_projection": True, "contour_levels": 12})
    assert checks[3][3] == {"contour_projection": False}
    with pytest.raises(ValueError):
        s.set_contour_projection(True, 0)


def test_surface_edge_color():
    sess = RecordingSession()
    s = Series(sess, 7, 0, "surface", "s")
    s.set_show_edges(True, color=(1.0, 0.0, 0.0))
    change = sess.changes[0]
    assert change["table"] == "SurfaceState" and change["values"]["show_edges"] is True
    assert change["values"]["edge_color"] == pytest.approx(
        {"r": 1.0, "g": 0.0, "b": 0.0, "a": 1.0})
    with pytest.raises(ValueError):
        s.set_show_edges(True, color=(1.0, 0.0))


def test_axes_3d_light():
    sess = RecordingSession()
    ax = Axes(sess, 7, 1, is_3d=True)
    ax.set_light_mode("Headlight")
    ax.set_light_angles(30, 45)
    ax.set_fog(0.3)
    r0, r1, r2 = sess.changes
    assert (r0["node"], r0["table"], r0["values"]["light_mode"],
            r0["index"]) == (P.NODE_AXES, "Axes3DState", "Headlight", 1)
    # the angles go as the direction vector Axes3D::light_angles computes
    az, el = math.radians(30.0), math.radians(45.0)
    direction = {"x": math.cos(el) * math.cos(az),
                 "y": math.cos(el) * math.sin(az), "z": math.sin(el)}
    assert r1["table"] == "Axes3DState"
    assert r1["values"]["light_dir"] == pytest.approx(direction)
    assert r2["table"] == "Axes3DState" and r2["values"]["fog"] == pytest.approx(0.3)
    with pytest.raises(ValueError):
        ax.set_light_mode("spot")
