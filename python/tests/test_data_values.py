"""What the values a user passes become: gaps, dates and points of the wrong size.

plot(), set_data(), append() and the grids take the same values the same way.
"""

import datetime
import math
import os
import sys
import time

import pytest

np = pytest.importorskip("numpy")

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra as sp  # noqa: E402
import spectra.pyplot as plt  # noqa: E402
from spectra import _axes, _codec as codec, _easy, _protocol as P, _series  # noqa: E402
from tests.test_easy_live_data import easy  # noqa: E402,F401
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


@pytest.fixture(params=["UTC0", "IST-2IDT,M3.4.4/26,M10.5.0"], ids=["UTC", "Israel"])
def time_zone(request, monkeypatch):
    """The time zone of the PC: UTC, and Israel's (2 hours ahead, 3 in summer)."""
    if not hasattr(time, "tzset"):   # Windows: in the zone it has
        yield
        return
    with monkeypatch.context() as env:
        env.setenv("TZ", request.param)
        time.tzset()
        yield
    time.tzset()


# The same two instants, a day apart, in each of the forms plot() takes.  A time
# without a zone is shown as it is, on any PC.
DATES = {
    "days": np.array(["2026-01-01", "2026-01-02"], "M8[D]"),
    "milliseconds": np.array(["2026-01-01", "2026-01-02"], "M8[ms]"),
    "nanoseconds": np.array(["2026-01-01", "2026-01-02"], "M8[ns]"),
    "a list of NumPy dates": [np.datetime64("2026-01-01"), np.datetime64("2026-01-02")],
    "a list of datetimes": [
        datetime.datetime(2026, 1, d, tzinfo=datetime.timezone.utc) for d in (1, 2)
    ],
    "a list of datetimes in another zone": [
        datetime.datetime(2026, 1, d, 5, tzinfo=datetime.timezone(datetime.timedelta(hours=5)))
        for d in (1, 2)
    ],
    "a list of datetimes without a zone": [datetime.datetime(2026, 1, d) for d in (1, 2)],
    "a list of dates": [datetime.date(2026, 1, d) for d in (1, 2)],
    "an array of datetime objects": np.array([datetime.datetime(2026, 1, d) for d in (1, 2)]),
    "an array of date objects": np.array([datetime.date(2026, 1, d) for d in (1, 2)]),
}


@pytest.mark.parametrize("form", list(DATES))
@pytest.mark.parametrize("call", ["line", "set_data", "append"])
def test_dates_are_epoch_seconds_everywhere(session, time_zone, call, form):  # noqa: F811
    fig = session.figure("f")
    line = fig.subplot(1, 1, 1).line([], [])
    if call == "line":   # as sp.plot() converts them
        line.set_data(_easy._to_values(DATES[form]), [1.0, 2.0])
    else:
        getattr(line, call)(DATES[form], [1.0, 2.0])
    assert _points(session, fig)[0] == [START, START + DAY]
    assert _easy._to_list(DATES[form]) == [START, START + DAY]
    assert _easy._is_datetime_like(DATES[form])   # the axis shows dates


def test_dates_of_pandas_are_those_of_the_list(time_zone):
    pd = pytest.importorskip("pandas")
    times = [datetime.datetime(2026, 7, 1, h) for h in (8, 9)]
    want = _easy._to_list(np.array(times, "M8[s]"))
    for data in (times, pd.to_datetime(times), pd.Series(times), pd.Series(times, dtype=object),
                 [pd.Timestamp(t) for t in times]):
        assert _easy._to_list(data) == want
        assert list(_easy._to_values(data)) == want
        assert _easy._is_datetime_like(data)
    assert math.isnan(_easy._to_list([pd.NaT])[0])


# 2026-01-01 00:00 in the forms one position takes.
ONE_DATE = {
    "datetime": datetime.datetime(2026, 1, 1),
    "date": datetime.date(2026, 1, 1),
    "datetime with a zone": datetime.datetime(2026, 1, 1, tzinfo=datetime.timezone.utc),
    "NumPy day": np.datetime64("2026-01-01"),
    "NumPy nanoseconds": np.datetime64("2026-01-01", "ns"),
}


@pytest.mark.parametrize("form", list(ONE_DATE))
def test_one_date_wherever_a_position_goes(easy, time_zone, form):  # noqa: F811
    at, end = ONE_DATE[form], START + DAY
    ax = plt.subplots()[1]
    ax.plot(DATES["a list of dates"], [1, 2])
    doc = lambda: _doc(easy._session, ax._ax._figure_id)  # noqa: E731

    # Limits, and the same read back.
    for call in (lambda: plt.xlim(at, end), lambda: ax.set_xlim(at, end),
                 lambda: ax.set(xlim=(at, end)), lambda: ax.axis([at, end, 0, 1]),
                 lambda: sp.xlim(at, end), lambda: ax.set_xlim(left=at)):
        plt.xlim(0, end)
        call()
        assert plt.xlim() == ax.get_xlim() == (START, end)
        assert doc()["axes"][0]["axes"][1]["x_limits"] == {"lower": START, "upper": end}
    ax.set_ylim(at, end)
    assert ax.get_ylim() == (START, end)

    # Lines, bands, ticks and texts.
    def first_x(series):
        data = doc()["data"][series.index]
        values = data["samples"][1]
        return data.get("x_offset", 0.0) + values["x"][0]

    for series in (ax.axvline(at), sp.vline(at), ax.vlines(at, 0, 1), ax.vlines([at], 0, 1),
                   ax.hlines(1, at, end), ax.axvspan(at, end)):
        assert first_x(series) == START
    for set_ticks in (ax.set_xticks, sp.xticks):
        set_ticks([at, end])
        assert doc()["axes"][0]["axes"][1]["xticks"]["positions"] == [START, end]
    assert ax.text(at, 1, "a").position == (START, 1.0)
    note = ax.annotate("a", xy=(at, 1), xytext=(at, 2))
    assert note.position == (START, 2.0) and note._arrow == (START, 1.0)
    assert note.set_position(at, 3).position == (START, 3.0)
    ax.imshow([[1, 2]], extent=(at, end, 0, 1))
    assert ax.get_xlim() == (START, end)

    if isinstance(at, datetime.date):
        line = sp.plot([], [])
        sp.append(line, at, 5.0)
        assert first_x(line) == START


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
        with pytest.raises(TypeError, match="_xyz"):
            call([5.0, 6.0, 7.0], [5.0, 6.0, 7.0])
    # Another client's request that does not fit is an error, not a success.
    with pytest.raises(Exception, match="x, y, z"):
        session._request(P.REQ_APPEND_DATA, codec.encode_req_append_data(
            figure_id=fig.id, series_index=series.index, data=[1.0, 2.0, 3.0, 4.0]))
    assert _doc(session, fig.id)["data"][0]["samples"][1]["z"] == [0.0, 1.0]
