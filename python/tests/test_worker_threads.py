"""A session that waits for its windows: other threads use it, windows fail."""

import os
import sys
import threading
import time
import types
import warnings

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _easy  # noqa: E402
from spectra._session import Session  # noqa: E402
from tests.test_ipc_roundtrip import backend_session, session  # noqa: E402,F401


def test_append_from_a_thread_while_show_blocks(backend_session, monkeypatch):  # noqa: F811
    monkeypatch.setenv("SPECTRA_IPC_TIMEOUT", "1")
    fig = backend_session.figure("f")
    line = fig.subplot(1, 1, 1).line([], [])
    fig._visible = fig._shown_once = True   # show() waits, without a window
    errors = []

    def work():
        try:
            for i in range(300):
                line.append([float(i)], [0.0])
        except Exception as e:
            errors.append(e)
        finally:
            fig._visible = False

    thread = threading.Thread(target=work)
    start = time.monotonic()
    thread.start()
    backend_session.show()
    thread.join()
    assert errors == []
    assert time.monotonic() - start < 5.0


def test_a_curve_follows_its_slider_at_the_rate_of_the_display(session, monkeypatch):  # noqa: F811
    state = _easy._EasyState()
    state._session = session
    monkeypatch.setattr(_easy, "_state", state)
    turn = iter(range(10**6))
    monkeypatch.setattr(_easy, "_poll_knob_values", lambda s: {"a": float(next(turn))})
    applied = []

    class Binding:
        def values(self, knobs):
            return [knobs["a"]]

        def apply(self, values):
            applied.append(values)

    state._interactive_bindings.append(Binding())
    _easy._ensure_interactive_loop()
    time.sleep(1.0)
    for stop in state._live_stop_events:
        stop.set()
    state._live_threads[0].join()
    assert len(applied) > 30


def test_a_slider_at_rest_is_read_seldom():
    assert _easy._knob_poll_interval(float("inf")) >= 0.05


def test_a_window_that_did_not_open_is_reported(monkeypatch):
    from spectra._codec import PayloadEncoder
    from spectra import _protocol as P

    session = object.__new__(Session)
    session._closed = True
    fig = types.SimpleNamespace(_id=4, _visible=True)
    session._figures = [fig]

    def closed(reason):
        enc = PayloadEncoder()
        enc.put_u64(P.TAG_FIGURE_ID, 4)
        enc.put_string(P.TAG_REASON, reason)
        fig._visible = True
        session._handle_event(
            {"header": {"type": P.EVT_WINDOW_CLOSED}, "payload": enc.take()})
        assert not fig._visible

    with warnings.catch_warnings():
        warnings.simplefilter("error")
        closed("user_close")
    with pytest.warns(RuntimeWarning, match="did not open .exit code 1."):
        closed("failed to start: exit code 1")


def test_is_visible_reads_what_has_arrived():
    """A script that sleeps with time.sleep() reads no messages in between."""
    from spectra import _codec_fb  # noqa: F401
    from spectra import _protocol as P
    from spectra._codec import PayloadEncoder
    from spectra._figure import Figure

    enc = PayloadEncoder()
    enc.put_u64(P.TAG_FIGURE_ID, 4)
    enc.put_string(P.TAG_REASON, "user_close")
    waiting = [{"header": {"type": P.EVT_WINDOW_CLOSED}, "payload": enc.take()}]
    session = object.__new__(Session)
    session._closed = True
    session._lock = threading.Lock()
    session._transport = types.SimpleNamespace(
        wait_readable=lambda timeout: bool(waiting), recv=lambda: waiting.pop(0))
    closed, other = Figure(session, 4), Figure(session, 5)
    session._figures = [closed, other]
    closed._visible = other._visible = True
    assert not closed.is_visible
    assert other.is_visible

    waiting.append(None)   # the connection is gone
    assert not other.is_visible
