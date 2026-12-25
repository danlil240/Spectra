"""When windows open (easy API vs pyplot), show(block=...), no-display errors,
headless mode and the live helpers — without a backend."""

import os
import sys
import warnings

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra as sp  # noqa: E402
import spectra._easy as easy  # noqa: E402
import spectra._inline as inline  # noqa: E402
import spectra.pyplot as plt  # noqa: E402
from tests.test_python_mpl_api import _FakeAxes  # noqa: E402


class _Fig:
    _next_id = 1

    def __init__(self, session):
        self._session = session
        self._id = _Fig._next_id
        _Fig._next_id += 1
        self._visible = False
        self._shown_once = False
        self._window_id = 0
        self._size = None
        self._style = None
        self.shown = 0
        self.closed = []
        self.saved = []
        self._axes = {}

    @property
    def id(self):
        return self._id

    def subplot(self, rows, cols, index):
        ax = self._axes.setdefault((rows, cols, index), _FakeAxes(index - 1))
        ax._figure_id = self._id
        return ax

    subplot3d = subplot

    @property
    def axes(self):
        return list(self._axes.values())

    @property
    def is_visible(self):
        return self._visible

    def show(self, window_id=0):
        self.shown += 1
        self._visible = True
        self._shown_once = True

    def close_window(self):
        self.closed.append("window")
        self._visible = False

    def close(self):
        self.closed.append("figure")

    def savefig(self, path, **kw):
        self.saved.append((path, kw))
        return str(path)


class _Session:
    def __init__(self):
        self.figures = []
        self.blocked = 0
        self._animators = []
        self._transport = None
        self._live_thread_count = 0

    def figure(self, title="", width=0, height=0):
        fig = _Fig(self)
        self.figures.append(fig)
        return fig

    def show(self):
        self.blocked += 1

    def close(self):
        pass


@pytest.fixture
def session(monkeypatch):
    st = easy._state
    st.shutdown()
    sess = _Session()
    monkeypatch.setattr(st, "_session", sess)
    monkeypatch.setenv("DISPLAY", ":99")
    monkeypatch.delenv("SPECTRA_DISPLAY", raising=False)
    monkeypatch.setattr(inline._settings, "mode", None)
    monkeypatch.setattr(plt, "_interactive", False)
    plt._figures.clear()
    yield sess
    st._session = None
    st.shutdown()
    plt._figures.clear()


def test_easy_plot_opens_the_window_at_once(session):
    sp.plot([1, 2, 3])
    assert [f.shown for f in session.figures] == [1]


def test_pyplot_plot_waits_for_show(session):
    plt.plot([1, 2, 3])
    fig, ax = plt.subplots()
    ax.plot([1, 2], [3, 4])
    ax.set_title("t")
    assert [f.shown for f in session.figures] == [0, 0]
    plt.savefig("out.png")
    assert [f.shown for f in session.figures] == [0, 0]  # a file, still no window
    assert session.figures[1].saved
    plt.show()
    assert [f.shown for f in session.figures] == [1, 1]
    assert session.blocked == 1


def test_pyplot_show_block_false_returns(session):
    plt.plot([1, 2, 3])
    plt.show(block=False)
    assert session.figures[0].shown == 1 and session.blocked == 0
    plt.show(False)
    assert session.blocked == 0
    plt.show(block=True)
    assert session.blocked == 1


def test_pyplot_interactive_mode_opens_on_plot_and_never_blocks(session):
    plt.plot([1, 2, 3])
    assert session.figures[0].shown == 0
    plt.ion()
    assert session.figures[0].shown == 1  # ion() shows what is pending
    plt.figure()
    plt.plot([3, 2, 1])
    assert session.figures[1].shown == 1
    plt.show()
    assert session.blocked == 0
    plt.ioff()
    plt.show()
    assert session.blocked == 1


def test_pyplot_draw_and_pause_open_windows(session, monkeypatch):
    waited = []
    monkeypatch.setattr(plt, "_drain_events", lambda s: waited.append(s))
    plt.plot([1, 2, 3])
    plt.pause(0.25)
    assert session.figures[0].shown == 1 and waited == [0.25]
    fig = plt.figure()
    plt.plot([1, 2])
    fig.canvas.draw()
    fig.canvas.flush_events()
    assert session.figures[1].shown == 1 and waited == [0.25, 0.0]


def test_no_display_show_raises_and_easy_plot_warns_once(session, monkeypatch):
    monkeypatch.delenv("DISPLAY", raising=False)
    monkeypatch.delenv("WAYLAND_DISPLAY", raising=False)
    monkeypatch.setattr(sys, "platform", "linux")
    plt.plot([1, 2, 3])
    with pytest.raises(RuntimeError, match="SPECTRA_DISPLAY=inline"):
        plt.show()
    assert session.figures[0].shown == 0
    plt.savefig("still-works.png")
    assert session.figures[0].saved
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        sp.figure()
        sp.plot([1, 2, 3])
        sp.plot([3, 2, 1])
    assert len([x for x in w if "no display" in str(x.message)]) == 1
    assert session.figures[1].shown == 0
    with pytest.raises(RuntimeError, match="no display"):
        sp.show()


def test_display_check_only_applies_to_x11_platforms(monkeypatch):
    monkeypatch.delenv("DISPLAY", raising=False)
    monkeypatch.delenv("WAYLAND_DISPLAY", raising=False)
    monkeypatch.setenv("SPECTRA_TRANSPORT", "socket")
    for platform in ("win32", "darwin"):
        monkeypatch.setattr(sys, "platform", platform)
        assert easy._display_problem() == ""
    monkeypatch.setattr(sys, "platform", "linux")
    assert "no display" in easy._display_problem()
    monkeypatch.setenv("WAYLAND_DISPLAY", "wayland-0")
    assert easy._display_problem() == ""


def test_a_session_without_windows_says_so_once_and_show_raises(session, monkeypatch):
    session._local = True
    monkeypatch.setattr(easy._state, "_warned_no_display", False)
    with pytest.warns(RuntimeWarning, match="has no windows"):
        sp.plot([1, 2, 3])
    with warnings.catch_warnings():
        warnings.simplefilter("error")
        sp.plot([3, 2, 1])
        sp.tab("second")
        sp.plot([1, 2])
        sp.savefig("out.png")
        plt.plot([1, 2])
    assert session.figures[1].saved
    assert [f.shown for f in session.figures] == [0] * len(session.figures)
    for opens_a_window in (sp.show, plt.show, sp.use_window):
        with pytest.raises(RuntimeError, match="savefig"):
            opens_a_window()


@pytest.mark.parametrize("value", ["inline", "headless", "agg"])
def test_headless_mode_never_opens_windows_and_keeps_the_figure(session, monkeypatch, value):
    monkeypatch.setenv("SPECTRA_DISPLAY", value)
    monkeypatch.delenv("DISPLAY", raising=False)
    plt.plot([1, 2, 3])
    sp.plot([1, 2, 3])
    plt.show()          # returns at once, opens nothing
    sp.show()
    assert all(f.shown == 0 for f in session.figures) and session.blocked == 0
    plt.savefig("after-show.png")   # the figure is still current, like Agg
    assert session.figures[0].saved


def test_close_all_closes_open_windows(session):
    sp.plot([1, 2, 3])
    fig = session.figures[0]
    sp.close_all()
    assert fig.closed == ["window", "figure"]


def test_live_sets_title_and_label_and_stops_on_error(session, capsys):
    import time

    session._request = lambda *a, **k: {}
    stop = sp.live(lambda t: 0.5, fps=200, title="Sine", label="sin(t)")
    fig = session.figures[0]
    ax = fig.axes[0]
    deadline = time.monotonic() + 2.0
    while not ax.created and time.monotonic() < deadline:
        time.sleep(0.01)
    stop.set()
    easy._state._live_threads[-1].join(timeout=2.0)
    capsys.readouterr()   # the fake series has no set_data(): not what is tested here
    assert ax.title == "Sine" and fig.shown == 1
    assert ax.created[0].kind == "line" and ax.created[0].kw["label"] == "sin(t)"

    def broken(t):
        raise ValueError("boom")

    sp.figure()
    sp.live(broken, fps=200)
    thread = easy._state._live_threads[-1]
    thread.join(timeout=2.0)
    assert not thread.is_alive()       # reported once, then the live plot stops
    err = capsys.readouterr().err
    assert err.count("the callback raised an exception") == 1 and "boom" in err
    easy.stop_live()


@pytest.mark.parametrize("window_closes", [False, True])
def test_a_live_plot_that_ends_lets_the_window_rest(session, window_closes):
    from spectra import _protocol as P

    sent = []
    session._request = lambda kind, *a, **k: sent.append(kind) or {}

    def update(t):
        if window_closes:
            session.figures[0]._visible = False

    sp.live(update, fps=200, duration=10.0 if window_closes else 0.02)
    easy._state._live_threads[-1].join(timeout=2.0)
    # The window redraws at the frame rate until it is told to stop.
    assert [k for k in sent if k in (P.REQ_ANIM_START, P.REQ_ANIM_STOP)] == [
        P.REQ_ANIM_START, P.REQ_ANIM_STOP]


def test_live_animates_the_current_3d_axes(session, capsys):
    session._request = lambda *a, **k: {}
    ax = sp.subplot3d(1, 1, 1)
    got = []

    def update(t, dt, axes):
        got.append(axes)
        easy._state._live_stop_events[-1].set()

    sp.live(update, fps=200, title="Path")
    easy._state._live_threads[-1].join(timeout=2.0)
    fig = session.figures[0]
    assert fig.axes == [ax] and got and got[0] is ax and ax.title == "Path"

    sp.live(lambda t: 0.5, fps=200)   # nothing to append to in 3D: say so, once
    easy._state._live_threads[-1].join(timeout=2.0)
    assert "set_data_xyz" in capsys.readouterr().err
    assert fig.axes == [ax] and not ax.created
    easy.stop_live()


def test_frame_pacer_needs_no_session():
    pacer = sp.FramePacer(fps=500)
    assert pacer.pace() >= 0.0          # the easy API has no session yet: plain sleep
    assert pacer.pace(None) >= 0.0


def test_launcher_starts_the_daemon_with_idle_exit():
    import inspect

    from spectra import _launcher

    assert '"--idle-exit"' in inspect.getsource(_launcher.ensure_backend)


def test_a_figure_opened_by_hand_gets_no_second_window(session):
    fig = sp.figure("My Plot")
    fig.show()
    sp.show()
    assert fig.shown == 1
    fig._visible = False   # its user closed the window
    sp.plot([1, 2])
    sp.show()
    assert fig.shown == 1


def test_figure_without_a_window(session):
    fig = sp.figure("only a file", show=False)
    sp.plot([1, 2, 3])
    sp.savefig("a.png")
    assert fig.shown == 0
    sp.show(block=False)
    assert fig.shown == 1


def _save_figures(n):
    for i in range(n):
        sp.figure()
        sp.plot([1, 2, 3])
        sp.savefig(f"batch_{i}.png")


def test_a_script_that_saves_many_figures_opens_no_window_for_each(session, monkeypatch):
    monkeypatch.delattr(sys, "ps1", raising=False)
    with pytest.warns(UserWarning, match="use_inline") as caught:
        _save_figures(5)
    assert len(caught) == 1
    assert [f.shown for f in session.figures] == [1, 1, 0, 0, 0]
    easy._close_saved()    # at the end of the script
    assert [bool(f.closed) for f in session.figures] == [True, True, False, False, False]


def test_windows_the_script_asked_for_stay(session, monkeypatch):
    monkeypatch.delattr(sys, "ps1", raising=False)
    with pytest.warns(UserWarning, match="use_inline"):
        _save_figures(3)
    sp.show(block=False)
    assert [f.shown for f in session.figures] == [1, 1, 1]
    easy._close_saved()
    assert not any(f.closed for f in session.figures)


def test_one_saved_figure_keeps_its_window(session, monkeypatch, recwarn):
    monkeypatch.delattr(sys, "ps1", raising=False)
    sp.plot([1, 2, 3])
    for i in range(4):
        sp.savefig(f"frame_{i}.png")
    easy._close_saved()
    assert not session.figures[0].closed and not recwarn.list


def test_figures_saved_in_a_console_keep_their_windows(session, monkeypatch, recwarn):
    monkeypatch.setattr(sys, "ps1", ">>> ", raising=False)
    _save_figures(4)
    easy._close_saved()
    assert [f.shown for f in session.figures] == [1] * 4 and not recwarn.list
    assert not any(f.closed for f in session.figures)


def test_pyplot_finds_figures_by_number_and_name(session):
    one = plt.figure(1)
    top = plt.subplot(2, 1, 1)
    plt.subplot(2, 1, 2)
    two = plt.figure(2)
    plt.plot([3, 4])
    assert plt.subplot(1, 1, 1) is plt.gca() and len(two.axes) == 1
    assert plt.figure(1) is one is plt.gcf() and plt.gca()._key == (2, 1, 2)
    assert plt.subplot(2, 1, 1) is top and len(one.axes) == 2
    named = plt.figure("A")
    assert plt.figure(num="A") is named and named.number == 3
    assert plt.figure(two) is two and plt.gcf() is two
    assert plt.get_fignums() == [1, 2, 3] and len(session.figures) == 3
    assert plt.fignum_exists(2) and plt.fignum_exists("A") and not plt.fignum_exists(9)

    plt.close(1)
    assert session.figures[0].closed and plt.gcf() is two
    plt.close(1)                 # unknown now: ignored, as is an unknown name
    plt.close("B")
    assert plt.get_fignums() == [2, 3]
    plt.close("A")
    plt.close()
    assert plt.get_fignums() == [] and all(f.closed for f in session.figures)
    assert plt.figure().number == 1


def test_a_loop_on_one_figure_number_keeps_one_figure(session):
    for _ in range(5):
        plt.figure(1)
        plt.clf()
        plt.plot([1, 2, 3])
        plt.show(block=False)
    assert len(session.figures) == 1 and session.figures[0].shown == 1
    session.figures[0]._visible = False     # its user closed the window
    plt.figure(1)
    plt.plot([1, 2, 3])
    plt.show(block=False)
    assert [f.shown for f in session.figures] == [1, 1]
    fig, ax = plt.subplots(num=1, clear=True)
    assert fig.number == 1 and len(session.figures) == 2


def test_a_notebook_cell_starts_with_figure_one(session):
    plt.figure(1)
    easy._detach_current_figure()    # at the end of the cell
    plt.figure(1)
    assert len(session.figures) == 2 and plt.get_fignums() == [1]
