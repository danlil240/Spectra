"""Session class — manages a single connection to the spectra-backend."""

import os
import threading
from typing import List, Optional, Union, TYPE_CHECKING

from . import _protocol as P
from . import _codec as codec
from ._transport import LocalTransport, Transport, connected, sleep
from ._launcher import (
    _broker_sockets,
    default_transport,
    ensure_backend,
    resolve_socket_path,
)
from ._errors import (
    ConnectionError,
    ProtocolError,
    BackendError,
    TimeoutError,
)
from ._blob import BlobStore
from ._log import log

if TYPE_CHECKING:
    from ._figure import Figure


# Reply timeout of a small request, in seconds ($SPECTRA_IPC_TIMEOUT overrides).
DEFAULT_IPC_TIMEOUT = 5.0
# Conservative backend throughput used to give large payloads more time: the
# backend decodes the data and forwards it to every window showing the figure.
_IPC_BYTES_PER_SECOND = 10e6
# Extra seconds for an offscreen export (software Vulkan renders slowly).
_EXPORT_EXTRA_TIMEOUT = 60.0


def _base_timeout() -> float:
    import os

    raw = os.environ.get("SPECTRA_IPC_TIMEOUT", "")
    try:
        value = float(raw) if raw else DEFAULT_IPC_TIMEOUT
    except ValueError:
        value = DEFAULT_IPC_TIMEOUT
    return value if value > 0 else DEFAULT_IPC_TIMEOUT


def _message_name(msg_type: int) -> str:
    for name in dir(P):
        if name.startswith("REQ_") and getattr(P, name) == msg_type:
            return name
    return f"0x{msg_type:04X}"



def welcome_or_raise(msg: Optional[dict], during: str = "handshake") -> dict:
    """The decoded WELCOME answering a HELLO.

    Raises ProtocolError with the backend's reason when it refused the client
    (RESP_ERR, e.g. another IPC protocol version).
    """
    if msg is None:
        raise ConnectionError(f"Backend closed connection during {during}")
    msg_type = msg["header"]["type"]
    if msg_type == P.RESP_ERR:
        _rid, code, message = codec.decode_resp_err(msg["payload"])
        raise ProtocolError(f"The Spectra backend refused this client: {message} (error {code})")
    if msg_type != P.WELCOME:
        raise ProtocolError(f"Expected WELCOME (0x{P.WELCOME:04X}), got 0x{msg_type:04X}")
    return codec.decode_welcome(msg["payload"])

class Session:
    """A connection to the spectra-backend daemon.

    Usage::

        s = Session()                        # auto-launch backend
        s = Session(socket="/path/to.sock")  # explicit socket
        s = Session(transport="local")       # in this process, no backend
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        line = ax.line(x, y)
        fig.show()
        s.show()                             # block until all windows closed
        s.close()

    A ``transport="local"`` session draws in this process: figures can be saved
    and shown inline, but not in windows, and there are no topics.  It needs
    libspectra_embed (part of the wheels).  ``SPECTRA_TRANSPORT=local`` chooses
    it for sessions that name neither a transport nor a socket.
    """

    def __init__(
        self,
        socket: Optional[str] = None,
        auto_launch: bool = True,
        transport: Optional[str] = None,
    ) -> None:
        if transport is None:
            transport = "socket" if socket else default_transport()
        if transport not in ("socket", "local"):
            raise ValueError(f"transport must be 'socket' or 'local', not {transport!r}")
        self._local = transport == "local"
        if self._local and socket:
            raise ValueError("a session in this process (transport='local') has no socket")
        self._socket_path = "" if self._local else resolve_socket_path(socket)
        self._transport: Union[Transport, LocalTransport, None] = None
        self._session_id: int = 0
        self._backend_mode: str = ""
        self._next_request_id: int = 0
        self._lock = threading.Lock()
        self._figures: List["Figure"] = []
        self._animators: List = []  # BackendAnimator instances
        self._blob_store = BlobStore()
        self._closed = False
        self._live_thread_count = 0  # number of active live threads using the socket
        # time.monotonic() at which the backend should be done with the data
        # sent so far (grows with large payloads; see _reply_timeout()).
        self._busy_until = 0.0
        self._data_bytes = 0  # series data sent so far (export timeout heuristic)
        connected.add(self)

        if self._local:
            self._connect()
            return

        # Connect with retry. When auto_launch is on, re-invoke
        # ensure_backend() on each retry so that a dying backend whose
        # socket disappears between ensure_backend() and _connect()
        # gets properly relaunched.
        import time as _time

        max_attempts = 3 if auto_launch else 1
        backoff = 0.25
        last_err: Optional[Exception] = None

        # Sockets found by discovery that turned out to be an in-process app's
        # topic broker. Those only relay topics and never answer figure
        # requests, so the session must not attach to them.  And backends that
        # refuse this client, such as one of another version that still runs.
        rejected: set = set()
        pinned = bool(socket) or bool(os.environ.get("SPECTRA_SOCKET"))

        for attempt in range(1, max_attempts + 1):
            try:
                while True:
                    running = _broker_sockets()
                    if auto_launch:
                        self._socket_path = ensure_backend(
                            self._socket_path, exclude=rejected
                        )
                    try:
                        self._connect()
                    except ProtocolError as exc:
                        # One that was just started would refuse the next time too.
                        if pinned or not auto_launch or self._socket_path not in running:
                            raise
                        log.warning("%s: %s; starting another backend", self._socket_path, exc)
                        rejected.add(self._socket_path)
                        self._socket_path = ""
                        continue
                    if self._backend_mode != "inproc" or pinned:
                        return  # success
                    log.info(
                        "socket %s is an in-process app's topic broker; "
                        "starting a dedicated backend instead",
                        self._socket_path,
                    )
                    rejected.add(self._socket_path)
                    self._disconnect_quietly()
                    self._socket_path = ""
                    if not auto_launch:
                        raise ConnectionError(
                            "Only an in-process Spectra app is running, and it "
                            "cannot host figures from Python. Start "
                            "spectra-backend or allow auto_launch."
                        )
            except (ConnectionError, OSError) as exc:
                last_err = exc
                log.warning("startup attempt %d/%d failed: %s",
                            attempt, max_attempts, exc)
                if attempt < max_attempts:
                    _time.sleep(backoff * attempt)

        raise ConnectionError(
            f"Failed to start after {max_attempts} attempts: {last_err}"
        ) from last_err

    def _open_transport(self) -> Union[Transport, LocalTransport]:
        return LocalTransport() if self._local else Transport.connect(self._socket_path)

    def _connect(self) -> None:
        """Connect to the backend and perform HELLO/WELCOME handshake.

        On failure, cleans up the transport so callers can safely retry.
        """
        log.debug("connecting to %s", self._socket_path)
        try:
            self._transport = self._open_transport()

            # Send HELLO
            hello_payload = codec.encode_hello(client_type="python")
            self._transport.send(
                msg_type=P.HELLO,
                payload=hello_payload,
            )

            # Receive WELCOME
            welcome = welcome_or_raise(self._transport.recv())
            self._session_id = welcome["session_id"]
            self._backend_mode = welcome.get("mode", "") or ""
            log.info("connected, session_id=%d", self._session_id)
        except Exception:
            # Clean up failed transport so retry starts fresh
            if self._transport is not None:
                try:
                    self._transport.close()
                except Exception:
                    pass
                self._transport = None
            raise

    def _disconnect_quietly(self) -> None:
        """Drop the current transport without sending anything."""
        if self._transport is not None:
            try:
                self._transport.close()
            except Exception:
                pass
            self._transport = None

    def _next_req_id_unlocked(self) -> int:
        """Increment and return next request ID. Caller must hold self._lock."""
        self._next_request_id += 1
        return self._next_request_id

    def _set_properties(
        self, figure_id: int, node: int, index: int, table: str, values: dict, annotation: int = 0
    ) -> None:
        """Set properties of one node with REQ_SET_PROPERTIES.

        @p table is the node's state table in src/doc/schema/doc_state.fbs
        ("SeriesState", "AxesState", ...), @p values its field values.
        """
        from . import _doc_encode

        props, state = _doc_encode.state_and_ids(table, values)
        payload = codec.encode_req_set_properties(
            figure_id, node, index, props, state, annotation=annotation
        )
        self._request(P.REQ_SET_PROPERTIES, payload)

    def _get_document(self, figure_id: int, samples: bool = False) -> dict:
        """Figure @p figure_id as the backend holds it (REQ_GET_DOCUMENT).

        Returns {"figure_id", "doc", "samples", "window_group", "live_fps"}:
        doc is a FigureDoc buffer (src/doc/schema/doc_state.fbs), the bytes
        windows and .spectra files get; samples, when asked for, are
        (series_index, append, SeriesData buffer) in the order they apply.
        Raises BackendError 404 for an unknown figure, 413 when the samples do
        not fit in one message.
        """
        from . import _codec_fb

        resp = self._request(P.REQ_GET_DOCUMENT, _codec_fb.encode_fb_req_get_document(figure_id, samples))
        return _codec_fb.decode_fb_resp_document(resp["payload"])

    def _add_knob(self, figure_id: int, name: str, value: float, lower: float, upper: float) -> None:
        """An interactive knob (REQ_ADD_KNOB); a name the figure already uses is ignored."""
        payload = codec.encode_req_add_knob(figure_id, name, value, lower, upper)
        self._request(P.REQ_ADD_KNOB, payload)

    def _set_properties_batch(self, changes: list) -> None:
        """Several REQ_SET_PROPERTIES changes in one message, applied in order.

        Each change is (figure_id, node, index, table, values) or
        (figure_id, node, index, table, values, annotation).
        """
        if not changes:
            return
        from . import _doc_encode

        encoded = []
        for change in changes:
            figure_id, node, index, table, values = change[:5]
            annotation = change[5] if len(change) > 5 else 0
            props, state = _doc_encode.state_and_ids(table, values)
            encoded.append((figure_id, node, index, annotation, props, state))
        self._request(P.REQ_SET_PROPERTIES, codec.encode_req_set_properties_batch(encoded))

    def _request(self, msg_type: int, payload: bytes = b"") -> dict:
        """Send a request and wait for the matching response.

        Returns the response message dict.
        Raises BackendError if RESP_ERR is received.

        Thread-safe: holds the lock for the entire send+recv cycle so that
        background threads (e.g. live streaming) cannot interleave recv()
        calls on the same socket.
        """
        # close() in another thread takes self._transport away.
        transport = self._transport
        if transport is None or not transport.is_open:
            raise ConnectionError(
                getattr(transport, "broken", None)
                or "Not connected to the Spectra backend: it ended, or this session was closed. "
                "The figures of this session are gone; new ones need a new Session() (sp.plot() "
                "and sp.figure() start one themselves)")

        with self._lock:
            req_id = self._next_req_id_unlocked()
            log.debug("_request send type=0x%04X req_id=%d", msg_type, req_id)
            timeout = self._reply_timeout(msg_type, len(payload))
            transport.set_timeout(timeout)
            transport.send(
                msg_type=msg_type,
                payload=payload,
                request_id=req_id,
                session_id=self._session_id,
            )

            # Read responses until we get one matching our request_id
            while True:
                try:
                    msg = transport.recv()
                except TimeoutError as exc:
                    raise TimeoutError(
                        f"The Spectra backend did not answer {_message_name(msg_type)} within "
                        f"{timeout:.0f} s. It may still be busy with a large dataset "
                        f"({len(payload) / 1e6:.1f} MB in this request). Try again, plot "
                        "fewer points (e.g. y[::10]), or allow more time with "
                        "SPECTRA_IPC_TIMEOUT=<seconds>."
                    ) from exc
                if msg is None:
                    transport.close()
                    raise ConnectionError("Backend closed connection")

                hdr = msg["header"]
                log.debug("_request recv type=0x%04X req_id=%d (waiting for %d)",
                          hdr["type"], hdr.get("request_id", 0), req_id)

                # Check for error response
                if hdr["type"] == P.RESP_ERR:
                    rid, code, message = codec.decode_resp_err(msg["payload"])
                    if rid == req_id or rid == 0:
                        log.debug("backend error code=%d msg=%s", code, message)
                        raise BackendError(code, message)

                # Check for matching request_id
                if hdr["request_id"] == req_id:
                    return msg

                # Check for RESP_OK matching our request
                if hdr["type"] == P.RESP_OK:
                    rid = codec.decode_resp_ok(msg["payload"])
                    if rid == req_id:
                        return msg

                # Otherwise it's an event or unrelated message — store for later
                self._handle_event(msg)

    def _reply_timeout(self, msg_type: int, payload_len: int) -> float:
        """Seconds to wait for the reply to a request carrying ``payload_len`` bytes.

        The base timeout plus the time the backend needs for this payload and
        for any large payload sent just before it (which it may still be
        forwarding to a window): 5M points (40 MB) get about 4 s extra.
        Offscreen exports (savefig, inline PNGs) render every point, so they
        get a minute plus 1 s per MB of data sent in this session.
        """
        import time

        now = time.monotonic()
        self._busy_until = max(self._busy_until, now) + payload_len / _IPC_BYTES_PER_SECOND
        if msg_type in (P.REQ_APPEND_DATA, P.REQ_SET_SAMPLES):
            self._data_bytes += payload_len
        timeout = _base_timeout() + (self._busy_until - now)
        if msg_type == P.REQ_EXPORT_FIGURE:
            timeout += _EXPORT_EXTRA_TIMEOUT + self._data_bytes / 1e6
        return timeout

    def _register_animator(self, animator) -> None:
        """Register a BackendAnimator: show() / ipc_sleep() then run its frames."""
        if animator not in self._animators:
            self._animators.append(animator)

    def _unregister_animator(self, animator) -> None:
        """Unregister a BackendAnimator."""
        try:
            self._animators.remove(animator)
        except ValueError:
            pass

    def _tick_animators(self) -> None:
        """Run the due frame of every registered BackendAnimator (never under the lock)."""
        import time

        for anim in list(self._animators):
            anim._tick_if_due(time.perf_counter())

    def _animator_wait(self, limit: float) -> float:
        """Seconds until the next animator frame is due, at most ``limit``."""
        import time

        now = time.perf_counter()
        wait = limit
        for anim in self._animators:
            wait = min(wait, max(anim._seconds_until_due(now), 0.0))
        return wait

    def _handle_event(self, msg: dict) -> None:
        """Handle asynchronous events from the backend."""
        hdr = msg["header"]
        if hdr["type"] == P.EVT_WINDOW_CLOSED:
            figure_id, window_id, reason = codec.decode_evt_window_closed(msg["payload"])
            log.info("EVT_WINDOW_CLOSED figure=%d window=%d reason=%s",
                     figure_id, window_id, reason)
            if reason.startswith("failed to start"):
                import warnings

                warnings.warn(
                    f"the window of figure {figure_id} did not open ({reason[17:]}). "
                    "SPECTRA_DEBUG_LOG=<file>, set before the backend starts, keeps what "
                    "the backend and its windows report.",
                    RuntimeWarning,
                    stacklevel=2,
                )
            # Mark figure as not visible
            for fig in self._figures:
                if fig._id == figure_id:
                    fig._visible = False
                    break
        elif hdr["type"] == P.BLOB_RELEASE:
            blob_name = codec.decode_blob_release(msg["payload"])
            if blob_name:
                self._blob_store.release_blob(blob_name)

    def figure(
        self, title: str = "", width: int = P.DEFAULT_WINDOW_WIDTH, height: int = P.DEFAULT_WINDOW_HEIGHT
    ) -> "Figure":
        """Create a new figure. Returns a Figure proxy."""
        from ._figure import Figure

        title = "" if title is None else title
        if not isinstance(title, str):
            raise TypeError(f"the first argument is the title of the figure, a string, not {title!r}; "
                            "give the size in pixels as width=700, height=450")
        try:
            width, height = int(width), int(height)
        except (TypeError, ValueError):
            width = height = 0
        if width < 1 or height < 1:
            raise ValueError("width and height of a figure must be whole numbers of pixels above 0")
        payload = codec.encode_req_create_figure(title=title, width=width, height=height)
        resp = self._request(P.REQ_CREATE_FIGURE, payload)

        _, figure_id = codec.decode_resp_figure_created(resp["payload"])
        fig = Figure(self, figure_id, title)
        fig._size = (int(width), int(height))
        self._figures.append(fig)
        # spectra.style.use() / style.context(): new figures take that style.
        from . import style as _style

        if _style.current() is not None:
            fig.apply_style(_style.current())
        return fig

    def reconnect(self, session_id: int = 0, session_token: str = "") -> dict:
        """Reconnect to an existing backend session and restore state.

        If session_id is 0, accepts any active session.
        Returns a dict with figure_ids from the restored snapshot.
        Raises BackendError on session mismatch.
        """
        if self._transport is None or not self._transport.is_open:
            # Need to re-establish transport first
            self._transport = self._open_transport()
            hello_payload = codec.encode_hello(client_type="python")
            self._transport.send(msg_type=P.HELLO, payload=hello_payload)
            welcome = welcome_or_raise(self._transport.recv(), "reconnect handshake")
            self._session_id = welcome["session_id"]

        sid = session_id if session_id != 0 else self._session_id
        payload = codec.encode_req_reconnect(session_id=sid, session_token=session_token)
        resp = self._request(P.REQ_RECONNECT, payload)

        # Response is RESP_SNAPSHOT — extract figure IDs
        figure_ids = []
        if resp["header"]["type"] == P.RESP_SNAPSHOT:
            from . import _codec_fb

            figure_ids = _codec_fb.decode_fb_snapshot_figure_ids(resp["payload"])

        self._closed = False
        return {"session_id": self._session_id, "figure_ids": figure_ids}

    def list_figures(self) -> List[int]:
        """Query the backend for all figure IDs in this session."""
        payload = codec.encode_req_list_figures()
        resp = self._request(P.REQ_LIST_FIGURES, payload)
        _, figure_ids = codec.decode_resp_figure_list(resp["payload"])
        return figure_ids

    @property
    def figures(self) -> List["Figure"]:
        """List of all figures created in this session."""
        return list(self._figures)

    @property
    def session_id(self) -> int:
        return self._session_id

    def show(self) -> None:
        """Block until all visible figure windows are closed.

        When live threads are active, they own the socket and handle all
        IPC (including EVT_WINDOW_CLOSED).  This method just polls the
        _visible flags.  When no live threads are running, this method
        does its own select+recv event loop.
        """
        if self._transport is None or not self._transport.is_open:
            return

        # Show all figures that haven't been shown yet
        for fig in self._figures:
            if not fig._visible and not fig._shown_once:
                fig.show()

        import time

        log.debug("show() blocking, live_threads=%d, figures=%d",
                  self._live_thread_count,
                  sum(1 for f in self._figures if f._visible))

        while any(f._visible for f in self._figures):
            if self._transport is None or not self._transport.is_open:
                break
            if self._animators:
                self._tick_animators()

            # If live threads are running, they own the socket — just
            # sleep and re-check _visible flags.
            if self._live_thread_count > 0:
                time.sleep(self._animator_wait(0.1))
                continue

            # No live threads — do our own event drain.
            try:
                ready = self._transport.wait_readable(self._animator_wait(0.1))
            except (ValueError, OSError):
                break

            if ready and not self._read_event():
                break

        if any(f._visible for f in self._figures) and not self._closed:
            log.warning("the connection to the Spectra backend was lost; its windows are closed")
        log.debug("show() returning")

    def _read_event(self, wait: float = 0.01) -> bool:
        """Handle the message that ``wait_readable()`` reported.  False when the
        connection is closed.

        Another thread's request may be reading it, or have read it: then
        nothing is left here, and ``recv()`` would wait for the next message
        with the lock held.  ``wait``: how long to leave the socket to a request
        that is under way.
        """
        transport = self._transport
        if transport is None:
            return False
        if not self._lock.acquire(blocking=False):
            sleep(wait)
            return True
        try:
            if not transport.wait_readable(0):
                return True
            msg = transport.recv()
        except (ValueError, ConnectionError):   # closed meanwhile, or in the middle of a message
            return False
        finally:
            self._lock.release()
        if msg is None:
            return False
        self._handle_event(msg)
        return True

    def _read_waiting_events(self) -> None:
        """Handle the messages that have arrived, without waiting for more."""
        try:
            while (self._transport is not None and not self._lock.locked()
                   and self._transport.wait_readable(0)):
                if not self._read_event(0):
                    for fig in self._figures:
                        fig._visible = False
                    self._disconnect_quietly()
                    break
        except (ValueError, OSError):   # closed meanwhile
            pass

    def _is_lost(self) -> bool:
        """Whether the backend is gone, or this session was closed."""
        self._read_waiting_events()
        return self._transport is None or not self._transport.is_open

    @property
    def blob_store(self) -> BlobStore:
        """Access the blob store for shared memory management."""
        return self._blob_store

    def close(self) -> None:
        """Gracefully disconnect from the backend."""
        if self._closed:
            return
        self._closed = True

        # Stop all animators
        for anim in list(self._animators):
            anim._running = False
        self._animators.clear()

        # Cleanup blob store
        self._blob_store.cleanup_all()

        if self._transport is not None and self._transport.is_open:
            try:
                self._transport.send(
                    msg_type=P.REQ_DISCONNECT,
                    session_id=self._session_id,
                )
            except Exception:
                pass
            self._transport.close()
        self._transport = None

    def __enter__(self) -> "Session":
        return self

    def __exit__(self, *args) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            pass
