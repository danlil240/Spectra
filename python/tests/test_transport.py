"""The framed connection to the backend: what an interruption leaves behind."""

import os
import socket
import struct
import sys
import threading
import types

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _codec as codec
from spectra import _protocol as P
from spectra._errors import ConnectionError as SpectraConnectionError
from spectra._errors import ProtocolError
from spectra._session import Session
from spectra._transport import Transport, readable


class ScriptedSocket:
    """Gives the chunks one by one; an exception among them is raised."""

    def __init__(self, *chunks):
        self.chunks = list(chunks)

    def _next(self):
        item = self.chunks.pop(0)
        if isinstance(item, BaseException):
            raise item
        return item

    def recv(self, n):
        return self._next()

    def send(self, data):
        return min(self._next(), len(data))

    def gettimeout(self):
        return 1.0

    def fileno(self):
        return 0

    def close(self):
        pass


def _header(payload_len=0):
    return codec.encode_header(P.RESP_OK, payload_len, 1, 1, 1, 0)


@pytest.mark.parametrize("chunks", [
    (_header()[:10], KeyboardInterrupt()),
    (_header(100), b"12345", KeyboardInterrupt()),
    (_header(100), socket.timeout()),
    (_header()[:10], ConnectionResetError()),
    (_header(100), b"12345", ConnectionResetError()),
])
def test_a_message_that_is_cut_off_ends_the_connection(chunks):
    transport = Transport(ScriptedSocket(*chunks))
    with pytest.raises((KeyboardInterrupt, SpectraConnectionError)):
        transport.recv()
    assert not transport.is_open


def test_an_interrupted_send_ends_the_connection():
    transport = Transport(ScriptedSocket(1000, KeyboardInterrupt()))
    with pytest.raises(KeyboardInterrupt):
        transport.send(P.REQ_SHOW, b"x" * 5000)
    assert not transport.is_open


def test_an_interruption_between_messages_does_no_harm():
    transport = Transport(ScriptedSocket(KeyboardInterrupt(), _header()))
    with pytest.raises(KeyboardInterrupt):
        transport.recv()
    assert transport.is_open
    assert transport.recv()["header"]["type"] == P.RESP_OK


def test_later_calls_say_what_happened():
    transport = Transport(ScriptedSocket(b"not a Spectra message".ljust(P.HEADER_SIZE)))
    with pytest.raises(ProtocolError):
        transport.recv()
    session = Session.__new__(Session)
    session._transport = transport
    session._closed = True
    with pytest.raises(SpectraConnectionError, match="create a new session"):
        session._request(P.REQ_LIST_FIGURES)


def _killed_backend():
    """A connection whose other end was killed.

    Windows reports that as a reset, not as the end of the data.  A close
    without lingering does the same everywhere.
    """
    with socket.create_server(("127.0.0.1", 0)) as server:
        ours = socket.create_connection(server.getsockname(), timeout=5.0)
        theirs, _ = server.accept()
    linger = struct.pack("hh" if sys.platform == "win32" else "ii", 1, 0)
    theirs.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, linger)
    theirs.close()
    return Transport(ours)


def _cut_off_after(sent):
    ours, theirs = socket.socketpair()
    theirs.sendall(sent)
    theirs.close()
    return Transport(ours)


def test_a_killed_backend_ends_the_connection_like_a_closed_one():
    transport = _killed_backend()
    assert transport.wait_readable(5.0)
    assert transport.recv() is None


@pytest.mark.parametrize("lost", [
    _killed_backend,
    lambda: _cut_off_after(b""),
    lambda: _cut_off_after(_header()[:10]),
    lambda: _cut_off_after(_header(100)),
], ids=["killed", "closed", "in a header", "in a payload"])
def test_a_session_notices_that_the_backend_is_gone(lost):
    session = Session.__new__(Session)
    session._transport = lost()
    session._lock = threading.Lock()
    session._closed = True
    session._figures = [types.SimpleNamespace(_visible=True)]
    assert session._transport.wait_readable(5.0)
    assert session._is_lost()
    assert not session._figures[0]._visible


@pytest.mark.skipif(sys.platform == "win32", reason="select() counts there, not the numbers")
def test_a_program_with_many_open_files():
    import fcntl
    import resource

    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    if hard != resource.RLIM_INFINITY and hard < 2000:
        pytest.skip("not allowed to open that many")
    resource.setrlimit(resource.RLIMIT_NOFILE, (max(soft, 2000), hard))
    a, b = socket.socketpair()
    try:
        high = fcntl.fcntl(a.fileno(), fcntl.F_DUPFD, 1500)
        with a, b, socket.socket(fileno=high) as far:
            transport = Transport(far)
            assert not readable(far, 0) and not transport.wait_readable(0.01)
            assert transport.is_alive()
            b.sendall(b"x")
            assert readable(far, 1.0) and transport.wait_readable(1.0)
        with pytest.raises((OSError, ValueError)):
            readable(high, 0)
    finally:
        resource.setrlimit(resource.RLIMIT_NOFILE, (soft, hard))
