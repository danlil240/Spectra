"""What the values a user passes become: gaps, dates and points of the wrong size.

plot(), set_data(), append() and the grids take the same values the same way.
"""

import datetime
import math
import os
import sys

import pytest

np = pytest.importorskip("numpy")

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _axes, _codec as codec, _easy, _protocol as P, _series  # noqa: E402
from tests.test_ipc_roundtrip import _doc, backend_session, session  # noqa: E402,F401

DAY = 86400.0
START = 1767225600.0   # 2026-01-01 00:00 UTC


def _points(session, fig):  # noqa: F811
    """The x and y values of the first series, NaN as None."""
    data = _doc(session, fig.id)["data"][0]
    values = data["samples"][1]
    return tuple(
        [None if math.isnan(v) else v + data.get(offset, 0.0) for v in values[axis]]
        for axis, offset in (("x", "x_offset"), ("y", "y_offset"))
    )


def _masked(dtype):
    return np.ma.masked_array(np.array([1, -999, 3], dtype=dtype), mask=[0, 1, 0])


@pytest.mark.parametrize("dtype", ["float64", "float32", "int32"])
@pytest.mark.parametrize("call", ["line", "set_data", "append"])
def test_a_masked_value_is_a_gap(session, call, dtype):  # noqa: F811
    fig = session.figure("f")
    x, y = np.arange(3.0), _masked(dtype)
    if call == "line":
        fig.subplot(1, 1, 1).line(x, y)
    else:
        getattr(fig.subplot(1, 1, 1).line([], []), call)(x, y)
    assert _points(session, fig) == ([0.0, 1.0, 2.0], [1.0, None, 3.0])


def test_a_masked_value_is_a_gap_in_every_converter():
    for dtype in ("float64", "float32", "int16", "bool"):
        for convert in (_easy._to_list, _easy._to_values, _series._as_samples):
            assert math.isnan(convert(_masked(dtype))[1]), (dtype, convert)
        rows, cols, _, flat = _axes._grid(_masked(dtype).reshape(1, 3), allow_rgb=False)
        assert (rows, cols) == (1, 3) and math.isnan(flat[1]) and flat[0] == 1.0, dtype
    dates = np.ma.masked_array(np.array(["2026-01-01", "2026-01-02"], "M8[D]"), mask=[0, 1])
    got = _easy._to_values(dates)
    assert got[0] == START and math.isnan(got[1])


# The same two instants, a day apart, in each of the forms plot() takes.
DATES = {
    "days": np.array(["2026-01-01", "2026-01-02"], "M8[D]"),
    "milliseconds": np.array(["2026-01-01", "2026-01-02"], "M8[ms]"),
    "nanoseconds": np.array(["2026-01-01", "2026-01-02"], "M8[ns]"),
    "a list of NumPy dates": [np.datetime64("2026-01-01"), np.datetime64("2026-01-02")],
    "a list of datetimes": [
        datetime.datetime(2026, 1, d, tzinfo=datetime.timezone.utc) for d in (1, 2)
    ],
}


@pytest.mark.parametrize("form", list(DATES))
@pytest.mark.parametrize("call", ["line", "set_data", "append"])
def test_dates_are_epoch_seconds_everywhere(session, call, form):  # noqa: F811
    fig = session.figure("f")
    line = fig.subplot(1, 1, 1).line([], [])
    if call == "line":   # as sp.plot() converts them
        line.set_data(_easy._to_values(DATES[form]), [1.0, 2.0])
    else:
        getattr(line, call)(DATES[form], [1.0, 2.0])
    assert _points(session, fig)[0] == [START, START + DAY]
    assert _easy._to_list(DATES[form]) == [START, START + DAY]


def test_durations_are_seconds():
    for data in (
        np.array([1500, 2500], "m8[ms]"),
        [np.timedelta64(1500, "ms"), np.timedelta64(2500, "ms")],
        [datetime.timedelta(seconds=1.5), datetime.timedelta(seconds=2.5)],
    ):
        assert list(_series._as_float64(data)) == [1.5, 2.5]
        assert _easy._to_list(data) == [1.5, 2.5]


@pytest.mark.parametrize("kind", ["line3d", "scatter3d"])
def test_two_coordinates_for_a_3d_series_are_refused(session, kind):  # noqa: F811
    fig = session.figure("f")
    corners = [0.0, 1.0], [0.0, 1.0], [0.0, 1.0]
    series = fig.subplot3d(1, 1, 1)._add_series_3d(kind, *corners)
    for call in (series.append, series.set_data):
        with pytest.raises(TypeError, match="set_data_xyz"):
            call([5.0, 6.0, 7.0], [5.0, 6.0, 7.0])
    # Another client's request that does not fit is an error, not a success.
    with pytest.raises(Exception, match="x, y, z"):
        session._request(P.REQ_APPEND_DATA, codec.encode_req_append_data(
            figure_id=fig.id, series_index=series.index, data=[1.0, 2.0, 3.0, 4.0]))
    assert _doc(session, fig.id)["data"][0]["samples"][1]["z"] == [0.0, 1.0]
