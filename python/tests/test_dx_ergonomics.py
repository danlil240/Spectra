"""Regression tests for DX-09 through DX-12 Python ergonomics and safety fixes."""

from __future__ import annotations

import os
import sys
import tempfile
from unittest import mock

import pytest

from spectra import _easy as easy
from spectra import _launcher as launcher
from spectra._axes import Axes
from spectra._figure import Figure
from spectra._series import Series, _as_float64, _try_interleave_numpy


class _FakeSession:
    # An older backend: the old requests.
    _backend_protocol = (1, 1)

    def __init__(self):
        self._figures = []
        self.requests = []
        self._next_series = 0

    def _request(self, msg_type, payload=b""):
        self.requests.append((msg_type, payload))
        # Return RESP_SERIES_ADDED with incrementing index when needed
        from spectra import _codec as codec
        from spectra import _protocol as P

        if msg_type == P.REQ_ADD_SERIES:
            idx = self._next_series
            self._next_series += 1
            return {"payload": codec.encode_resp_series_added(1, idx)}
        return {"payload": b""}


def test_append_auto_increments_x_on_series():
    session = _FakeSession()
    series = Series(session, figure_id=1, series_index=0, series_type="line")
    recorded = []

    def fake_append(self, x, y):
        recorded.append((list(x), list(y)))

    with mock.patch.object(Series, "append", fake_append):
        easy.append(series, 10.0)
        easy.append(series, 20.0)
        easy.append(series, [30.0, 40.0])

    assert recorded == [([0.0], [10.0]), ([1.0], [20.0]), ([2.0, 3.0], [30.0, 40.0])]


def test_append_accepts_numpy_scalars():
    np = pytest.importorskip("numpy")
    session = _FakeSession()
    series = Series(session, figure_id=1, series_index=0, series_type="line")
    recorded = []

    def fake_append(self, x, y):
        recorded.append((list(x), list(y)))

    with mock.patch.object(Series, "append", fake_append):
        easy.append(series, np.float32(1.5))
        easy.append(series, np.int64(3))

    assert recorded[0][0] == [0.0]
    assert pytest.approx(recorded[0][1][0]) == 1.5
    assert recorded[1] == ([1.0], [3.0])


@pytest.mark.skipif(sys.platform == "win32", reason="Unix domain socket stat check")
def test_launcher_refuses_to_unlink_regular_file(tmp_path):
    victim = tmp_path / "important_data.csv"
    victim.write_text("a,b\n1,2\n")

    with mock.patch.object(launcher, "_can_connect", return_value=False), mock.patch.object(
        launcher, "_find_backend_binary", return_value="/bin/true"
    ):
        with pytest.raises(RuntimeError, match="non-socket"):
            launcher.ensure_backend(socket_path=str(victim))

    assert victim.exists()
    assert victim.read_text() == "a,b\n1,2\n"


def test_figure_close_removes_from_session_figures():
    session = _FakeSession()
    fig = Figure(session, figure_id=1, title="Test")
    session._figures.append(fig)

    fig.close()
    assert fig not in session._figures
    assert not fig._visible


def test_figure_savefig_honors_dpi_and_validates():
    from spectra import _codec as codec

    session = _FakeSession()
    fig = Figure(session, figure_id=1, title="Test")
    fig._size = (800, 600)

    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "out.png")
        fig.savefig(out, dpi=192)
        _, payload = session.requests[-1]
        decoded = codec.decode_req_export_figure(payload)
        assert decoded["width"] == 1600
        assert decoded["height"] == 1200

        with pytest.raises(ValueError, match="dpi"):
            fig.savefig(out, dpi=0)


def test_axes_add_series_rejects_mismatch_before_backend_request():
    session = _FakeSession()
    ax = Axes(session, figure_id=1, axes_index=0)

    with pytest.raises(ValueError, match="same length"):
        ax.line([1.0, 2.0], [1.0])

    assert len(session.requests) == 0
    assert len(ax.series) == 0


def test_series_rejects_multidimensional_numpy_arrays():
    np = pytest.importorskip("numpy")
    mat = np.zeros((2, 3), dtype=np.float64)

    with pytest.raises(ValueError, match="1-D"):
        _as_float64(mat)

    with pytest.raises(ValueError, match="1-D"):
        _try_interleave_numpy(mat, mat)
