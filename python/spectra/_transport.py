"""Message framing for the Spectra IPC protocol: over a socket, or in this process."""

import contextlib
import ctypes
import errno
import math
import os
import select
import socket
import sys
import threading
import time
import weakref
from collections import deque
from typing import Deque, Optional

from . import _protocol as P
from . import _codec as codec
from ._errors import ConnectionError, ProtocolError, TimeoutError
from ._log import log


def connect_unix_socket(path: str, timeout: Optional[float]) -> socket.socket:
    """A socket connected to the Unix domain socket at *path*."""
    family = getattr(socket, "AF_UNIX", None)
    if family is None and sys.platform != "win32":
        raise OSError("AF_UNIX sockets are not supported on this platform")
    sock = socket.socket(1 if family is None else family, socket.SOCK_STREAM)
    try:
        if family is None:
            from . import _windows

            _windows.connect(sock, path)   # answers at once: the peer is on this machine
            sock.settimeout(timeout)
        else:
            sock.settimeout(timeout)
            sock.connect(path)
    except BaseException:
        sock.close()
        raise
    return sock


def clock_for(seconds: float):
    """A context in which a wait of *seconds* ends on time, also on Windows.

    Idle loops wait 0.1 s and need no more than the clock Windows has anyway.
    """
    if sys.platform == "win32" and 0 < seconds < 0.1:
        from . import _windows

        return _windows.fine_clock()
    return contextlib.nullcontext()


def sleep(seconds: float) -> None:
    """time.sleep(), which Python before 3.11 ends late on Windows."""
    with clock_for(seconds):
        time.sleep(seconds)


# Every session and publisher, for _after_fork().
connected: "weakref.WeakSet" = weakref.WeakSet()


def _after_fork() -> None:
    """In a forked child: the connections are the parent's.  Closes the child's copies
    without a word to the backend; whoever goes on in the child connects anew."""
    for owner in list(connected):
        owner._lock = threading.Lock()   # another thread may have held it
        if owner._transport is not None:
            owner._transport.abandon()


if hasattr(os, "register_at_fork"):
    os.register_at_fork(after_in_child=_after_fork)


def readable(sock, timeout: float) -> bool:
    """Whether *sock* (a socket or its number) has something to read within *timeout* s.

    Raises ValueError or OSError when it is closed.
    """
    fd = sock if isinstance(sock, int) else sock.fileno()
    if fd >= 1024 and hasattr(select, "poll"):   # more than select() can take
        poll = select.poll()
        poll.register(fd, select.POLLIN)
        events = poll.poll(math.ceil(timeout * 1000))
        if events and events[0][1] & select.POLLNVAL:
            raise OSError(errno.EBADF, os.strerror(errno.EBADF))
        return bool(events)
    return bool(select.select([fd], [], [], timeout)[0])


class Transport:
    """Wraps a Unix domain socket connection with framed message send/recv."""

    __slots__ = ("_sock", "_seq", "broken")

    def __init__(self, sock: socket.socket) -> None:
        self._sock = sock
        self._seq = 0
        self.broken: Optional[str] = None   # why a message was cut off, if one was

    @staticmethod
    def connect(path: str, timeout: float = 5.0) -> "Transport":
        """Connect to a Unix domain socket at the given path."""
        try:
            log.debug("transport connect start path=%s timeout=%.1fs", path, timeout)
            sock = connect_unix_socket(path, timeout)
            log.debug("transport connected path=%s", path)
            return Transport(sock)
        except OSError as e:
            log.error("transport connect failed path=%s err=%s", path, e)
            raise ConnectionError(f"Failed to connect to {path}: {e}") from e

    def close(self) -> None:
        if self._sock is not None:
            try:
                log.debug("transport closing socket fd=%s", self._sock.fileno())
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    def abandon(self) -> None:
        """Close it in a process that got it from its parent."""
        self.broken = "This session belongs to the process that made it; create a new one"
        self.close()

    @property
    def is_open(self) -> bool:
        return self._sock is not None

    def is_alive(self) -> bool:
        """Return False if the peer has already closed/reset the socket.

        This is a non-consuming check: a healthy Spectra backend does not send
        unsolicited bytes to publishers, but if bytes are pending we only peek.
        """
        if self._sock is None:
            return False
        try:
            if not readable(self._sock, 0):
                return True
            data = self._sock.recv(1, socket.MSG_PEEK)
            return bool(data)
        except OSError:
            return False

    def set_timeout(self, seconds: Optional[float]) -> None:
        """Set how long a blocking send/recv may wait (None = forever)."""
        if self._sock is not None:
            self._sock.settimeout(seconds)

    def fileno(self) -> int:
        if self._sock is None:
            return -1
        return self._sock.fileno()

    def wait_readable(self, timeout: float) -> bool:
        """Wait up to ``timeout`` seconds for a message to arrive.

        Raises ValueError or OSError when the connection is closed.
        """
        with clock_for(timeout):
            return readable(self.fileno(), timeout)

    def send(
        self,
        msg_type: int,
        payload: bytes = b"",
        request_id: int = 0,
        session_id: int = 0,
        window_id: int = 0,
    ) -> int:
        """Send a framed message. Returns the sequence number used."""
        if self._sock is None:
            raise ConnectionError("Not connected")

        self._seq += 1
        seq = self._seq

        header = codec.encode_header(
            msg_type=msg_type,
            payload_len=len(payload),
            seq=seq,
            request_id=request_id,
            session_id=session_id,
            window_id=window_id,
        )

        data = header + payload
        try:
            self._sendall(data)
            log.debug(
                "transport send type=0x%04X seq=%d req_id=%d session=%d window=%d payload=%d",
                msg_type,
                seq,
                request_id,
                session_id,
                window_id,
                len(payload),
            )
        except OSError as e:
            self.close()
            raise ConnectionError(f"Send failed: {e}") from e
        except BaseException:   # Ctrl+C: part of the message may be sent
            self._break_off()
            raise

        return seq

    def _break_off(self) -> None:
        """Closes the connection in the middle of a message: the next would not be understood."""
        self.broken = "The connection was interrupted in a message; create a new session"
        self.close()

    def recv(self) -> Optional[dict]:
        """Receive a framed message. Returns dict with 'header' and 'payload' keys.

        Returns None if the connection ended between two messages.
        Raises ConnectionError on I/O error, ProtocolError on framing error.
        """
        if self._sock is None:
            raise ConnectionError("Not connected")
        header = bytearray()
        try:
            return self._recv_message(header)
        except BaseException:
            # Before the first byte (a timeout, Ctrl+C) nothing is lost.
            if header and self.is_open:
                self._break_off()
            raise

    def _recv_message(self, header: bytearray) -> Optional[dict]:
        # Read header
        header_bytes = self._recvall(P.HEADER_SIZE, header)
        if header_bytes is None:
            return None  # clean close

        hdr = codec.decode_header(header_bytes)
        if hdr is None:
            raise ProtocolError("Invalid message header (bad magic)")

        payload_len = hdr["payload_len"]
        if payload_len > P.MAX_PAYLOAD_SIZE:
            raise ProtocolError(f"Payload too large: {payload_len}")

        # Read payload
        if payload_len > 0:
            payload = self._recvall(payload_len)
            if payload is None:
                raise ConnectionError("Connection closed during payload read")
        else:
            payload = b""

        log.debug(
            "transport recv type=0x%04X seq=%d req_id=%d session=%d window=%d payload=%d",
            hdr["type"],
            hdr["seq"],
            hdr["request_id"],
            hdr["session_id"],
            hdr["window_id"],
            payload_len,
        )

        return {"header": hdr, "payload": payload}

    def _sendall(self, data: bytes) -> None:
        """Send all bytes, retrying on partial writes."""
        view = memoryview(data)
        total = len(data)
        sent = 0
        while sent < total:
            n = self._sock.send(view[sent:])
            if n == 0:
                raise ConnectionError("Connection closed during send")
            sent += n

    def _recvall(self, nbytes: int, buf: Optional[bytearray] = None) -> Optional[bytes]:
        """Receive exactly nbytes, into *buf* if given.

        Returns None if the connection ended before the first of them.
        """
        if buf is None:
            buf = bytearray()
        while len(buf) < nbytes:
            try:
                chunk = self._sock.recv(nbytes - len(buf))
            except socket.timeout as e:
                if len(buf) == 0:
                    # Nothing of the reply arrived yet: the stream is still in
                    # sync, so the caller may retry or carry on.
                    raise TimeoutError(f"Recv timed out after {self._sock.gettimeout()} s") from e
                # Half a message read: the stream cannot be resynchronised.
                self.close()
                raise ConnectionError(f"Recv failed mid-message: {e}") from e
            except (ConnectionResetError, ConnectionAbortedError) as e:
                # The other end is gone: how Windows reports a process that was
                # killed, and Linux one that had not read everything.
                if len(buf) == 0:
                    return None
                raise ConnectionError(f"Recv failed mid-message: {e}") from e
            except OSError as e:
                raise ConnectionError(f"Recv failed: {e}") from e
            if not chunk:
                if len(buf) == 0:
                    return None  # clean close
                raise ConnectionError("Connection closed mid-message")
            buf.extend(chunk)
        return bytes(buf)


class LocalTransport:
    """The backend inside this process: ``Transport``'s methods without a socket.

    A request is answered while it is sent.  Nothing arrives on its own, because
    there are no windows and no other clients.
    """

    __slots__ = ("_lib", "_client", "_seq", "_replies", "_lock")

    def __init__(self) -> None:
        from ._embed import _load_lib

        try:
            self._lib = _load_lib()
            request = self._lib.spectra_client_request
        except (OSError, AttributeError) as e:
            raise ConnectionError(
                f"A session in this process needs a current libspectra_embed: {e}"
            ) from e
        self._lib.spectra_client_create.argtypes = []
        self._lib.spectra_client_create.restype = ctypes.c_void_p
        self._lib.spectra_client_destroy.argtypes = [ctypes.c_void_p]
        self._lib.spectra_client_destroy.restype = None
        request.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_size_t),
        ]
        request.restype = ctypes.c_void_p
        self._lib.spectra_client_free_reply.argtypes = [ctypes.c_void_p]
        self._lib.spectra_client_free_reply.restype = None
        self._seq = 0
        self._replies: Deque[dict] = deque()
        # close() in one thread must not free the client under another's request.
        self._lock = threading.Lock()
        self._client = self._lib.spectra_client_create()
        if not self._client:
            raise ConnectionError(f"Could not start a session in this process: {self._why()}")

    def _why(self) -> str:
        self._lib.spectra_last_error.restype = ctypes.c_char_p
        return (self._lib.spectra_last_error() or b"unknown error").decode("utf-8", "replace")

    def close(self) -> None:
        with self._lock:
            if self._client:
                self._lib.spectra_client_destroy(self._client)
            self._client = None

    def abandon(self) -> None:
        """Forget it in a process that got it from its parent, where its GPU objects are."""
        self._lock = threading.Lock()
        self._client = None

    @property
    def is_open(self) -> bool:
        return bool(self._client)

    def is_alive(self) -> bool:
        return self.is_open

    def set_timeout(self, seconds: Optional[float]) -> None:
        """No effect: requests are answered by this process."""

    def fileno(self) -> int:
        return -1

    def wait_readable(self, timeout: float) -> bool:
        if not self.is_open:
            raise ValueError("The session is closed")
        if not self._replies:
            sleep(timeout)
        return bool(self._replies)

    def send(
        self,
        msg_type: int,
        payload: bytes = b"",
        request_id: int = 0,
        session_id: int = 0,
        window_id: int = 0,
    ) -> int:
        """Run a request; recv() returns its answers. Returns the sequence number."""
        self._seq += 1
        message = codec.encode_header(
            msg_type=msg_type,
            payload_len=len(payload),
            seq=self._seq,
            request_id=request_id,
            session_id=session_id,
            window_id=window_id,
        ) + payload
        size = ctypes.c_size_t(0)
        with self._lock:
            if not self._client:
                raise ConnectionError("Not connected")
            reply = self._lib.spectra_client_request(
                self._client, message, len(message), ctypes.byref(size)
            )
            if not reply:
                raise ProtocolError(f"The request was not understood: {self._why()}")
            try:
                data = ctypes.string_at(reply, size.value)
            finally:
                self._lib.spectra_client_free_reply(reply)
        at = 0
        while at < len(data):
            header = codec.decode_header(data[at : at + P.HEADER_SIZE])
            if header is None:
                raise ProtocolError("Invalid message header (bad magic)")
            at += P.HEADER_SIZE
            end = at + header["payload_len"]
            self._replies.append({"header": header, "payload": data[at:end]})
            at = end
        return self._seq

    def recv(self) -> Optional[dict]:
        """The next answer. Raises TimeoutError when there is none to wait for."""
        if self._replies:
            return self._replies.popleft()
        if not self.is_open:
            raise ConnectionError("Not connected")
        raise TimeoutError("The request was not answered")
