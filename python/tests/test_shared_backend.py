"""A real spectra-backend with windows and apps that this test plays itself.

The backend starts a stand-in for spectra-window that does nothing; the test then
connects as the window, reads what it wants to and closes when it wants to.  So the
rules between the backend, its clients and its windows are tested without a display.
Needs a built backend, like test_ipc_roundtrip.py.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import Session  # noqa: E402
from spectra import _codec as codec  # noqa: E402
from spectra import _protocol as P  # noqa: E402
from spectra._errors import BackendError  # noqa: E402
from spectra._transport import Transport  # noqa: E402
from tests.test_ipc_roundtrip import _backend_binary  # noqa: E402

pytestmark = pytest.mark.skipif(sys.platform == "win32", reason="the stand-in is a shell script")


class Peer:
    """A window or an app, as the backend sees one."""

    def __init__(self, path, client_type, build=""):
        self.transport = Transport.connect(path, timeout=10.0)
        self.transport.send(P.HELLO, codec.encode_hello(client_type, build))
        welcome = self.transport.recv()
        assert welcome["header"]["type"] == P.WELCOME
        self.window_id = welcome["header"]["window_id"]

    def send(self, msg_type, payload=b""):
        self.transport.send(msg_type, payload, window_id=self.window_id)

    def read(self, seconds=0.5):
        """Every message until none came for @p seconds; [] also when it was closed."""
        found = []
        while self.transport.is_open and self.transport.wait_readable(seconds):
            message = self.transport.recv()
            if message is None:
                self.transport.close()
                break
            found.append((message["header"]["type"], message["payload"]))
        return found

    def close(self):
        self.transport.close()


class Backend:
    def __init__(self, base, window_script="exec sleep 60"):
        self.base = base
        program = os.path.join(base, "spectra-backend")
        shutil.copy2(_backend_binary(), program)
        self.starts = os.path.join(base, "starts")   # a line of arguments per window started
        window = os.path.join(base, "spectra-window")
        with open(window, "w") as f:
            f.write(f'#!/bin/sh\necho "$@" >> {self.starts}\n{window_script}\n')
        os.chmod(window, 0o755)
        self.path = os.path.join(base, "b.sock")
        self.log = open(os.path.join(base, "log"), "wb")
        self.process = subprocess.Popen(
            [program, "--socket", self.path], stdout=self.log, stderr=self.log
        )
        self.peers = []
        self.sessions = []
        self.wait(lambda: os.path.exists(self.path), "the backend did not start")

    @staticmethod
    def wait(what, message, seconds=10.0):
        end = time.monotonic() + seconds
        while not what():
            assert time.monotonic() < end, message
            time.sleep(0.02)

    def session(self):
        self.sessions.append(Session(socket=self.path, auto_launch=False))
        return self.sessions[-1]

    def window(self):
        self.peers.append(Peer(self.path, "agent"))
        return self.peers[-1]

    def close(self):
        for s in self.sessions:
            s.close()
        for p in self.peers:
            p.close()
        self.process.terminate()
        self.process.wait(timeout=10)
        self.log.close()


@pytest.fixture
def backend(monkeypatch):
    if _backend_binary() is None:
        pytest.skip("spectra-backend not built")
    monkeypatch.setenv("SPECTRA_IPC_TIMEOUT", "3")
    base = tempfile.mkdtemp(prefix="spx")
    b = Backend(base)
    yield b
    b.close()
    shutil.rmtree(base, ignore_errors=True)


def test_a_window_that_does_not_read_stops_nobody(backend):
    s = backend.session()
    line = s.figure("busy").subplot(1, 1, 1).line([0, 1], [0, 1])
    s.figures[0].show()
    window = backend.window()   # reads nothing from here on
    values = [float(i) for i in range(100_000)]
    slowest = 0.0
    for i in range(6):
        start = time.monotonic()
        line.set_data(values, values)
        slowest = max(slowest, time.monotonic() - start)
        time.sleep(0.02)
    other = backend.session()
    other.figure("another client").subplot(1, 1, 1).line([0, 1], [0, 1])
    assert slowest < 1.0
    # It gets all of it when it reads again.
    assert P.STATE_SAMPLES in [t for t, _ in window.read()]


def test_a_client_that_stops_inside_a_message_holds_nobody_up(backend):
    stopped = Peer(backend.path, "python")
    backend.peers.append(stopped)
    # The header of a message of 1000 bytes, and 10 of them.
    header = codec.encode_header(P.REQ_LIST_FIGURES, 1000, 0, 1, 0, 0)
    stopped.transport._sock.sendall(header + b"x" * 10)
    time.sleep(0.2)   # the backend has read it
    start = time.monotonic()
    backend.session().figure("f")
    assert time.monotonic() - start < 2.0


def test_an_unknown_request_is_answered(backend):
    s = backend.session()
    with pytest.raises(BackendError, match="0x7777") as e:
        s._request(0x7777, b"\x01\x02")
    assert e.value.code == 501
    s.figure("f")


def test_the_figures_of_an_ended_script_go(backend):
    stays = backend.session()
    kept = stays.figure("kept")
    ended = Session(socket=backend.path, auto_launch=False)
    ended.figure("ended").subplot(1, 1, 1).line([0.0, 1.0], [1.0, 2.0])
    assert len(stays.list_figures()) == 2
    ended.close()
    backend.wait(lambda: stays.list_figures() == [kept.id], "the figure stayed")
