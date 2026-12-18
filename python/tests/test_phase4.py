"""Phase 4 Python IPC tests - reconnect, protocol version, batch context.

Tests are organized into suites:
  - TestReconnectCodec: extended reconnect codec tests
  - TestSessionReconnectAPI: Session.reconnect() API presence
  - TestAxesBatchContext: Axes.batch() context manager
  - TestProtocolVersionConstants: version constants match C++
  - TestReconnectSessionIdVariants: various session_id values

Run: python -m pytest tests/test_phase4.py -v
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra._codec import (
    PayloadDecoder,
    encode_header,
    decode_header,
    encode_req_reconnect,
    decode_req_reconnect,
)
from spectra import _protocol as P


# ─── Extended reconnect codec tests ──────────────────────────────────────────

class TestReconnectCodecExtended:
    """Extended reconnect codec verification."""

    def test_reconnect_zero_session(self):
        data = encode_req_reconnect(session_id=0)
        found = decode_req_reconnect(data)
        assert found["session_id"] == 0

    def test_reconnect_large_session_id(self):
        big_id = 0xDEADBEEFCAFEBABE
        data = encode_req_reconnect(session_id=big_id)
        found = decode_req_reconnect(data)
        assert found["session_id"] == big_id

    def test_reconnect_with_long_token(self):
        token = "a" * 256
        data = encode_req_reconnect(session_id=1, session_token=token)
        found = decode_req_reconnect(data)
        assert found["session_token"] == token

    def test_reconnect_unicode_token(self):
        token = "reconnect_\u00e9\u00e8\u00ea"
        data = encode_req_reconnect(session_id=1, session_token=token)
        found = decode_req_reconnect(data)
        assert found["session_token"] == token


class TestSessionReconnectAPI:
    """Verify Session.reconnect() exists."""

    def test_session_has_reconnect(self):
        from spectra._session import Session
        assert hasattr(Session, "reconnect")

    def test_reconnect_is_callable(self):
        from spectra._session import Session
        assert callable(getattr(Session, "reconnect"))


# ─── Axes batch context manager tests ────────────────────────────────────────

class TestAxesBatchContext:
    """Test Axes.batch() context manager (no backend)."""

    def test_axes_has_batch(self):
        from spectra._axes import Axes
        assert hasattr(Axes, "batch")

    def test_batch_context_class_exists(self):
        from spectra._axes import _AxesBatchContext
        assert _AxesBatchContext is not None

    def test_batch_context_has_set_xlim(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "set_xlim")

    def test_batch_context_has_set_ylim(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "set_ylim")

    def test_batch_context_has_set_xlabel(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "set_xlabel")

    def test_batch_context_has_set_ylabel(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "set_ylabel")

    def test_batch_context_has_set_title(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "set_title")

    def test_batch_context_has_grid(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "grid")

    def test_batch_context_has_legend(self):
        from spectra._axes import _AxesBatchContext
        assert hasattr(_AxesBatchContext, "legend")

    def test_batch_context_collects_updates(self):
        """Verify that the context manager collects updates without sending."""
        from spectra._axes import _AxesBatchContext, Axes

        ax = Axes.__new__(Axes)
        ax._session = None
        ax._figure_id = 1
        ax._index = 0
        ax._series_list = []
        ax._is_3d = False

        ctx = _AxesBatchContext(ax)
        ctx.set_xlim(0, 10)
        ctx.set_ylim(-1, 1)
        ctx.set_xlabel("X")

        assert [c[4] for c in ctx._changes] == [
            {"x_limits": (0.0, 10.0)}, {"y_limits": (-1.0, 1.0)}, {"xlabel": "X"}]

    def test_batch_context_sets_figure_id(self):
        from spectra._axes import _AxesBatchContext, Axes

        ax = Axes.__new__(Axes)
        ax._session = None
        ax._figure_id = 42
        ax._index = 3
        ax._series_list = []
        ax._is_3d = False

        ctx = _AxesBatchContext(ax)
        ctx.set_xlim(0, 10)

        figure_id, node, index, table, _ = ctx._changes[0]
        assert (figure_id, node, index, table) == (42, P.NODE_AXES, 3, "AxesState")


# ─── Protocol version constants ──────────────────────────────────────────────

class TestProtocolVersionConstants:
    """Verify protocol version constants match C++ header."""

    def test_protocol_major(self):
        assert P.PROTOCOL_MAJOR == 2

    def test_protocol_minor(self):
        assert P.PROTOCOL_MINOR == 0

    def test_header_size(self):
        assert P.HEADER_SIZE == 40

    def test_magic(self):
        assert P.MAGIC == b"\x53\x50"

    def test_max_payload_size(self):
        assert P.MAX_PAYLOAD_SIZE == 256 * 1024 * 1024


# ─── Reconnect session ID variants ──────────────────────────────────────────

class TestReconnectSessionIdVariants:
    """Test various session_id values for reconnect."""

    def test_session_id_one(self):
        data = encode_req_reconnect(session_id=1)
        found = decode_req_reconnect(data)
        assert found["session_id"] == 1

    def test_session_id_max_u32(self):
        data = encode_req_reconnect(session_id=0xFFFFFFFF)
        found = decode_req_reconnect(data)
        assert found["session_id"] == 0xFFFFFFFF

    def test_session_id_max_u64(self):
        data = encode_req_reconnect(session_id=0xFFFFFFFFFFFFFFFF)
        found = decode_req_reconnect(data)
        assert found["session_id"] == 0xFFFFFFFFFFFFFFFF


