"""Animation utilities for the Spectra Python client.

Provides IPC-aware sleep and frame pacing helpers that drain events
while waiting, preventing the backend from stalling on a blocked client.

Two animation modes:
  1. Python-driven: Python controls the loop with FramePacer
  2. Callback-driven: BackendAnimator calls on_tick at a fixed rate while
     Session.show() blocks (the frames are timed by this client)
"""

import time
from typing import TYPE_CHECKING, Callable, Optional

from ._transport import sleep

# Frames are timed with perf_counter(): on Windows monotonic() advances only
# every 15.6 ms before Python 3.13.

if TYPE_CHECKING:
    from ._session import Session


def ipc_sleep(session: "Session", duration: float) -> None:
    """Sleep for `duration` seconds while draining IPC events.

    Unlike time.sleep(), this keeps the IPC connection alive by
    processing incoming events (e.g. EVT_WINDOW_CLOSED) during the wait.

    Thread-safe: acquires the session lock before reading from the socket.
    Falls back to plain sleep if the lock is held by another thread
    (e.g. the main thread doing a _request() or show() recv).
    """
    if session._transport is None or not session._transport.is_open:
        sleep(duration)
        return

    deadline = time.perf_counter() + duration
    while True:
        if session._animators:
            session._tick_animators()
        remaining = deadline - time.perf_counter()
        if remaining <= 0:
            break

        timeout = min(remaining, 0.05, session._animator_wait(0.05))  # poll at 20 Hz
        try:
            ready = session._transport.wait_readable(timeout)
        except (ValueError, OSError):
            break

        if ready:
            # Try to acquire the lock without blocking — if another thread
            # is doing a _request() send+recv, just skip this read.
            acquired = session._lock.acquire(blocking=False)
            if not acquired:
                sleep(min(remaining, 0.01))
                continue
            try:
                # Another thread's request may have read what select() saw:
                # look again, or recv() would wait for the next message with
                # the lock held.
                if not session._transport.wait_readable(0):
                    continue
                msg = session._transport.recv()
            except ValueError:   # closed meanwhile
                break
            finally:
                session._lock.release()
            if msg is None:
                break
            session._handle_event(msg)


class FramePacer:
    """Simple frame pacer for Python-driven animation loops.

    Usage::

        pacer = FramePacer(fps=30)
        while running:
            update_data()
            series.set_data(x, y)
            pacer.pace(session)
    """

    __slots__ = ("_interval", "_last_time")

    def __init__(self, fps: float = 30.0) -> None:
        self._interval = 1.0 / max(fps, 1.0)
        self._last_time = time.perf_counter()

    @property
    def fps(self) -> float:
        return 1.0 / self._interval

    @fps.setter
    def fps(self, value: float) -> None:
        self._interval = 1.0 / max(value, 1.0)

    def pace(self, session: Optional["Session"] = None) -> float:
        """Wait until the next frame time, draining events. Returns dt since last call.

        ``session`` defaults to the session of the easy API (``sp.plot`` ...,
        ``spectra.pyplot``); pass it when you created a :class:`Session` yourself.
        Without any session this is a plain sleep.
        """
        if session is None:
            from . import _easy

            session = _easy._state._session
        if session is not None and session._animators:
            session._tick_animators()
        now = time.perf_counter()
        elapsed = now - self._last_time
        remaining = self._interval - elapsed
        if remaining > 0:
            if session is None:
                sleep(remaining)
            else:
                ipc_sleep(session, remaining)
        now = time.perf_counter()
        dt = now - self._last_time
        self._last_time = now
        return dt


class BackendAnimator:
    """Fixed-rate animation: ``on_tick(t, dt, frame_num)`` is called ``fps``
    times per second while :meth:`Session.show` (or ``sp.show()``,
    :func:`ipc_sleep`, :meth:`FramePacer.pace`) is running, and the window
    redraws continuously at that rate.

    The frames are timed by this client (like the Rust crate's
    ``Figure::animate``): the callback runs on the thread that waits in
    ``show()``, so it may call ``set_data`` etc. directly.  ``duration`` (in
    seconds, 0 = endless) stops the animation by itself.

    Usage::

        def on_tick(t, dt, frame_num):
            y = [math.sin(x_i + t) for x_i in x]
            series.set_data(x, y)

        animator = BackendAnimator(session, fig.id, fps=60)
        animator.on_tick = on_tick
        animator.start()
        fig.show()
        session.show()  # blocks until windows closed; ticks run here
        animator.stop()

    For most scripts :func:`spectra.live` is simpler.
    """

    __slots__ = (
        "_session", "_figure_id", "_fps", "_duration",
        "_running", "_on_tick", "_start", "_last", "_frame",
    )

    def __init__(
        self,
        session: "Session",
        figure_id: int,
        fps: float = 60.0,
        duration: float = 0.0,
    ) -> None:
        if not isinstance(figure_id, int):
            figure_id = getattr(figure_id, "id", figure_id)  # a Figure is fine too
        if not fps > 0:
            raise ValueError("fps must be > 0")
        self._session = session
        self._figure_id = figure_id
        self._fps = float(fps)
        self._duration = float(duration)
        self._running = False
        self._on_tick: Optional[Callable[[float, float, int], None]] = None
        self._start = 0.0
        self._last = 0.0
        self._frame = 0

    @property
    def on_tick(self) -> Optional[Callable[[float, float, int], None]]:
        return self._on_tick

    @on_tick.setter
    def on_tick(self, callback: Optional[Callable[[float, float, int], None]]) -> None:
        self._on_tick = callback

    @property
    def is_running(self) -> bool:
        return self._running

    def start(self) -> None:
        """Start the animation: the window redraws at ``fps`` and ticks begin."""
        from . import _protocol as P
        from . import _codec as codec

        if self._running:
            return
        payload = codec.encode_req_anim_start(
            self._figure_id, self._fps, self._duration
        )
        self._session._request(P.REQ_ANIM_START, payload)
        self._running = True
        self._start = self._last = time.perf_counter()
        self._frame = 0
        # Register this animator with the session for tick dispatch
        self._session._register_animator(self)

    def stop(self) -> None:
        """Stop the animation and the window's continuous redraw."""
        from . import _protocol as P
        from . import _codec as codec

        if not self._running:
            return
        self._running = False
        self._session._unregister_animator(self)
        payload = codec.encode_req_anim_stop(self._figure_id)
        try:
            self._session._request(P.REQ_ANIM_STOP, payload)
        except Exception:
            pass  # figure or connection already gone

    def _seconds_until_due(self, now: float) -> float:
        return self._start + self._frame / self._fps - now

    def _tick_if_due(self, now: float) -> None:
        """Run one frame when its time has come (frames missed while the
        callback was slow are skipped, not replayed)."""
        if not self._running or self._seconds_until_due(now) > 0:
            return
        t = now - self._start
        if self._duration > 0 and t >= self._duration:
            self.stop()
            return
        dt = now - self._last if self._frame else 1.0 / self._fps
        frame = self._frame
        self._last = now
        self._frame = max(self._frame + 1, int(t * self._fps) + 1)
        self.handle_tick(t, dt, frame)

    def handle_tick(self, t: float, dt: float, frame_num: int) -> None:
        """Call the ``on_tick`` callback for one frame."""
        if self._on_tick is not None:
            self._on_tick(t, dt, frame_num)
