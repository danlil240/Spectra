""
    "Tests for the Python topic publisher reconnect path."
    ""

    import os import shutil import sys import tempfile

        import pytest

            sys.path
                .insert(0, os.path.join(os.path.dirname(__file__), ".."))

                    from spectra import _protocol as P from spectra
                ._codec import PayloadEncoder from spectra
                ._errors import ConnectionError as SpectraConnectionError from
    spectra._errors import TimeoutError as SpectraTimeoutError import spectra.topic as topic_mod

    def _welcome(session_id = 123)
    : enc = PayloadEncoder() enc.put_u64(P.TAG_SESSION_ID, session_id) enc.put_u64(P.TAG_WINDOW_ID,
                                                                                   0) return {
    "header" : {"type" : P.WELCOME, "request_id" : 0},
    "payload" : enc.take(),
}

            def _ok(request_id)
    : return
{
    "header" : {"type" : P.RESP_OK, "request_id" : request_id}, "payload" : b "",
}

class FakeTransport:
    def __init__(self, path, *, alive=True, welcome=True):
        self.path = path
        self.is_open = True
        self.alive = alive
        self.sent = []
        self.closed = False
        self._responses = []
        if welcome:
            self._responses.append(_welcome())

    def is_alive(self):
        return self.alive and self.is_open

    def send(self, msg_type, payload=b"", request_id=0, session_id=0, window_id=0):
        self.sent.append(msg_type)
        if not self.alive:
            raise SpectraConnectionError("stale transport")
        if msg_type in (P.REQ_DECLARE_TOPIC, P.REQ_PUBLISH_TOPIC_SAMPLES):
            self._responses.append(_ok(request_id))

    def recv(self):
        if not self.alive:
            raise SpectraConnectionError("stale transport")
        if self._responses:
            return self._responses.pop(0)
        return None

    def close(self):
        self.closed = True
        self.is_open = False


def test_publisher_retries_next_candidate_when_newest_socket_fails(monkeypatch):
    transports = {}

    def fake_connect(path):
        transport = FakeTransport(path, welcome=(path == "good.sock"))
        transports[path] = transport
        return transport

    monkeypatch.setattr(
        topic_mod,
        "resolve_socket_candidates",
        lambda explicit=None: ["bad.sock", "good.sock"],
        raising=False,
    )
    monkeypatch.setattr(topic_mod, "resolve_socket_path", lambda explicit=None: "bad.sock")
    monkeypatch.setattr(topic_mod, "ensure_backend", lambda path: path)
    monkeypatch.setattr(topic_mod.Transport, "connect", staticmethod(fake_connect))

    pub = topic_mod.Publisher("demo/retry", auto_launch=False)

    assert pub.is_connected
    assert pub._socket_path == "good.sock"
    assert transports["bad.sock"].closed
    pub.close()


def test_publisher_starts_a_backend_when_the_only_one_is_ending(monkeypatch):
    """The backend of the script before may still accept, and close at once."""
    started = []
    monkeypatch.delenv("SPECTRA_SOCKET", raising=False)
    monkeypatch.setattr(topic_mod, "resolve_socket_candidates", lambda explicit=None: ["old.sock"])
    monkeypatch.setattr(topic_mod, "resolve_socket_path", lambda explicit=None: "")
    monkeypatch.setattr(topic_mod, "ensure_backend",
                        lambda path: started.append(path) or "new.sock")
    monkeypatch.setattr(topic_mod.Transport, "connect", staticmethod(
        lambda path: FakeTransport(path, welcome=path == "new.sock")))
    pub = topic_mod.Publisher("demo/restart")
    assert pub._socket_path == "new.sock" and started == [""]
    pub.close()


def test_many_publishers_start_quickly(monkeypatch):
    """Finding the backend took 50 ms for each of them."""
    import time

    from spectra import _launcher
    from tests.unix_server import unix_server

    base = tempfile.mkdtemp(prefix="spx")
    monkeypatch.setattr(_launcher, "_runtime_socket_dir", lambda: base)
    monkeypatch.delenv("SPECTRA_SOCKET", raising=False)
    connected = []
    monkeypatch.setattr(topic_mod.Transport, "connect", staticmethod(
        lambda path: connected.append(path) or FakeTransport(path)))
    path = os.path.join(base, "spectra-7.sock")
    with unix_server(path):
        start = time.monotonic()
        for i in range(40):
            topic_mod.Publisher(f"motor/{i}").close()
        assert time.monotonic() - start < 1.0
    assert connected == [path] * 40
    shutil.rmtree(base, ignore_errors=True)


def test_publisher_checks_cached_transport_liveness_before_publish(monkeypatch):
    transports = {}
    connect_order = []

    def fake_connect(path):
        connect_order.append(path)
        transport = FakeTransport(path)
        transports[path] = transport
        return transport

    monkeypatch.setattr(
        topic_mod,
        "resolve_socket_candidates",
        lambda explicit=None: ["old.sock"],
        raising=False,
    )
    monkeypatch.setattr(topic_mod, "resolve_socket_path", lambda explicit=None: "old.sock")
    monkeypatch.setattr(topic_mod, "ensure_backend", lambda path: path)
    monkeypatch.setattr(topic_mod.Transport, "connect", staticmethod(fake_connect))

    pub = topic_mod.Publisher("demo/liveness", auto_launch=False)
    old = transports["old.sock"]
    old.alive = False

    monkeypatch.setattr(
        topic_mod,
        "resolve_socket_candidates",
        lambda explicit=None: ["new.sock"],
        raising=False,
    )
    monkeypatch.setattr(topic_mod, "resolve_socket_path", lambda explicit=None: "new.sock")

    pub.publish(1.0, 2.0)

    assert connect_order == ["old.sock", "new.sock"]
    assert old.sent == [P.HELLO, P.REQ_DECLARE_TOPIC]
    assert pub._socket_path == "new.sock"
    pub.close()


def _bare_publisher(kind="2d"):
    pub = topic_mod.Publisher.__new__(topic_mod.Publisher)
    pub._stride = 3 if kind == "3d" else 2
    pub._closed = True
    pub._transport = None
    return pub


def test_publish_accepts_one_sequence_per_component():
    pub = _bare_publisher()
    assert pub._flatten(([0.0, 1.0, 2.0], [5.0, 6.0, 7.0])) == [0.0, 5.0, 1.0, 6.0, 2.0, 7.0]
    assert pub._flatten((1.0, 2.0)) == [1.0, 2.0]
    assert pub._flatten(([(0, 1), (2, 3)],)) == [0.0, 1.0, 2.0, 3.0]
    pub3 = _bare_publisher("3d")
    assert pub3._flatten(([0, 1], [2, 3], [4, 5])) == [0.0, 2.0, 4.0, 1.0, 3.0, 5.0]
    import pytest

    with pytest.raises(ValueError, match="same length"):
        pub._flatten(([0.0, 1.0], [5.0]))


def test_publisher_kind_by_name(monkeypatch):
    monkeypatch.setattr(topic_mod.Publisher, "_connect_and_declare", lambda self: True)
    assert topic_mod.Publisher("a", kind="2d").kind == topic_mod.KIND_SCALAR_2D
    assert topic_mod.Publisher("a", kind="3D").kind == topic_mod.KIND_SCALAR_3D
    import pytest

    with pytest.raises(ValueError, match="'2d' or '3d'"):
        topic_mod.Publisher("a", kind="4d")


def test_public_names_used_by_the_docs():
    import spectra

    assert callable(spectra.save_session) and callable(spectra.restore_session)
    assert hasattr(spectra.Axes, "subscribe_topic")
    assert "EmbedSurface" in spectra.__all__


def _publisher(monkeypatch, connect):
    monkeypatch.setattr(topic_mod, "resolve_socket_candidates", lambda explicit=None: ["a.sock"])
    monkeypatch.setattr(topic_mod.Transport, "connect", staticmethod(connect))
    return topic_mod.Publisher("demo", auto_launch=False)


def test_samples_that_are_not_confirmed_in_time_are_not_sent_again(monkeypatch):
    class BusyBroker(FakeTransport):
        busy = True

        def recv(self):
            if self.busy and self.sent[-1] == P.REQ_PUBLISH_TOPIC_SAMPLES:
                raise SpectraTimeoutError("busy")
            return super().recv()

        def wait_readable(self, timeout):
            return not self.busy

    made = []

    def connect(path):
        made.append(BusyBroker(path))
        return made[-1]

    pub = _publisher(monkeypatch, connect)
    pub.publish(1.0, 2.0)
    pub.publish([1.0, 2.0], [3.0, 4.0])   # the broker is still busy: does not wait again
    assert len(made) == 1
    assert made[0].sent.count(P.REQ_PUBLISH_TOPIC_SAMPLES) == 1
    assert pub.dropped == 2
    made[0].busy = False
    pub.publish(1.0, 2.0)
    assert made[0].sent.count(P.REQ_PUBLISH_TOPIC_SAMPLES) == 2
    assert pub.dropped == 2


def test_lost_samples_are_counted(monkeypatch):
    made = []

    def connect(path):
        made.append(FakeTransport(path, welcome=not made))
        return made[-1]

    pub = _publisher(monkeypatch, connect)
    pub.publish(1.0, 2.0)
    assert pub.dropped == 0
    made[0].alive = False
    pub.publish([1.0, 2.0, 3.0], [1.0, 2.0, 3.0])
    assert pub.dropped == 3


def test_publish_takes_numpy_numbers():
    np = pytest.importorskip("numpy")
    pub = _bare_publisher()
    assert pub._flatten((np.float32(1), np.int64(2))) == [1.0, 2.0]
    assert pub._flatten(([np.int32(1), np.float32(2)],)) == [1.0, 2.0]


def test_arrays_are_sent_as_they_are():
    np = pytest.importorskip("numpy")
    from spectra import _codec as codec

    pub = _bare_publisher()
    x, y = np.arange(5.0), np.arange(5, dtype=np.int16) * 2
    flat = [0.0, 0.0, 1.0, 2.0, 2.0, 4.0, 3.0, 6.0, 4.0, 8.0]
    pairs = np.array(flat).reshape(-1, 2)
    for args in ((x, y), (pairs,), (np.asfortranarray(pairs),), (np.array(flat, ">f4"),)):
        samples = pub._flatten(args)
        assert isinstance(samples, np.ndarray) and samples.tolist() == flat
        assert codec.encode_req_publish_topic_samples("t", samples) == \
            codec.encode_req_publish_topic_samples("t", flat)
    for bad, error in (((x, y[1:]), "same length"), ((np.zeros((4, 3)),), "2 components"),
                       ((pairs, pairs), "do not match"), ((x, x, x), "do not match")):
        with pytest.raises((ValueError, TypeError), match=error):
            pub._flatten(bad)
    assert len(pub._flatten((x[:0], y[:0]))) == 0
    when = np.array(["2026-12-25T00:00:01"], dtype="datetime64[ms]")
    assert pub._flatten((when, np.array([1.0]))).tolist() == [1798156801.0, 1.0]


def test_a_refused_publisher_says_why(monkeypatch):
    class RefusingBroker(FakeTransport):
        def send(self, msg_type, payload=b"", request_id=0, session_id=0, window_id=0):
            self.sent.append(msg_type)
            if msg_type == P.REQ_DECLARE_TOPIC:
                enc = PayloadEncoder()
                enc.put_u64(P.TAG_REQUEST_ID, request_id)
                enc.put_u32(P.TAG_ERROR_CODE, 409)
                enc.put_string(P.TAG_ERROR_MESSAGE, "Topic 'demo/twice' is already published")
                self._responses.append(
                    {
                        "header": {"type": P.RESP_ERR, "request_id": request_id},
                        "payload": enc.take(),
                    }
                )

    monkeypatch.setattr(topic_mod, "resolve_socket_candidates", lambda explicit=None: ["a.sock"])
    monkeypatch.setattr(topic_mod.Transport, "connect", staticmethod(RefusingBroker))

    with pytest.raises(SpectraConnectionError, match="demo/twice.*is already published") as e:
        topic_mod.Publisher("demo/twice", auto_launch=False)
    assert e.value.__cause__.code == 409
