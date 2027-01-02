"""Python requests round trip: against a real spectra-backend, and answered in
this process (Session(transport="local")).

Data and properties sent from Python must arrive in the backend's figure model
unchanged: the test sends them over the socket, asks the backend for each
figure's document (REQ_GET_DOCUMENT) and checks the decoded values, not just
that a capture happened.

Needs a built backend: set SPECTRA_BACKEND_PATH (CI does) or build it at
build/spectra-backend; and libspectra_embed (SPECTRA_EMBED_LIB).  No window is opened (no figure is shown), so no
display or GPU is needed.  Skipped when no backend binary is found.

Run: python -m pytest python/tests/test_ipc_roundtrip.py -v
"""

import io
import json
import math
import os
import subprocess
import sys
import tempfile
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P  # noqa: E402
from spectra._errors import BackendError  # noqa: E402
from spectra._session import Session  # noqa: E402
from tests.doc_decode import decode_document, decode_samples  # noqa: E402

_REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def _backend_binary():
    env = os.environ.get("SPECTRA_BACKEND_PATH")
    if env and os.path.isfile(env):
        return env
    exe = ".exe" if sys.platform == "win32" else ""
    local = os.path.join(_REPO, "build", "spectra-backend" + exe)
    return local if os.path.isfile(local) else None


def _embed_library():
    from spectra._embed import _find_library

    try:
        return _find_library()
    except FileNotFoundError:
        return None


@pytest.fixture
def backend_session():
    """A session with a spectra-backend process of its own."""
    if _backend_binary() is None:
        pytest.skip("spectra-backend not built")
    # Short private socket path (sun_path limit), own backend process.
    sock_dir = tempfile.mkdtemp(prefix="spx")
    sock = os.path.join(sock_dir, "b.sock")
    log = open(os.path.join(sock_dir, "backend.log"), "wb")
    proc = subprocess.Popen([_backend_binary(), "--socket", sock], stdout=log, stderr=log)
    try:
        deadline = time.monotonic() + 10.0
        while not os.path.lexists(sock):   # exists() cannot follow it on Windows
            if proc.poll() is not None or time.monotonic() > deadline:
                pytest.fail(f"backend did not start (exit={proc.poll()})")
            time.sleep(0.05)
        s = Session(socket=sock, auto_launch=False)
        try:
            yield s
        finally:
            s.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()


_FORKS = """
import multiprocessing, os, sys, warnings
import spectra as sp

def draw(i):
    sp.figure()
    sp.plot([1, 2, i])
    return sp.gcf()._session.session_id

if __name__ == "__main__":
    warnings.simplefilter("ignore", DeprecationWarning)   # threads and fork()
    sp.use_inline()
    line = sp.plot([1, 2, 3])
    own = sp.Session().figure("own").subplot(1, 1, 1).line([0], [1])
    pub = sp.Publisher("fork/topic")
    pub.publish(0.0, 1.0)
    child = os.fork()
    if child == 0:
        try:
            own.append([4.0], [5.0])
        except sp.ConnectionError as e:
            assert "belongs to the process that made it" in str(e)
            sys.exit(7)   # with the atexit functions
        sys.exit(1)
    assert os.waitpid(child, 0)[1] == 7 << 8
    line.append([3.0], [4.0])
    with multiprocessing.get_context("fork").Pool(3) as pool:
        ids = pool.map(draw, range(6))
    assert sp.gcf()._session.session_id and len(ids) == 6
    line.append([5.0], [6.0])
    own.append([5.0], [6.0])
    pub.publish(1.0, 2.0)
    assert pub.is_connected and pub.dropped == 0
    print("done")
"""


@pytest.mark.skipif(not hasattr(os, "fork") or sys.platform == "darwin", reason="needs fork()")
def test_a_forked_process_gets_a_session_of_its_own(backend_session, tmp_path):
    script = tmp_path / "forks.py"
    script.write_text(_FORKS, encoding="utf-8")
    env = {**os.environ, "SPECTRA_SOCKET": backend_session._socket_path,
           "PYTHONPATH": os.path.join(_REPO, "python")}
    env.pop("SPECTRA_TRANSPORT", None)
    r = subprocess.run([sys.executable, str(script)], env=env, capture_output=True, text=True,
                       timeout=60)
    assert r.stdout == "done\n" and r.returncode == 0, r.stderr


def test_the_easy_api_goes_on_when_the_backend_has_ended(monkeypatch):
    if _backend_binary() is None:
        pytest.skip("spectra-backend not built")
    import spectra as sp
    from spectra import _easy

    base = tempfile.mkdtemp(prefix="spx")
    state = _easy._EasyState()
    monkeypatch.setattr(_easy, "_state", state)
    monkeypatch.setattr(state, "_show_figure", lambda fig, explicit: None)
    backends = []

    def start():
        sock = os.path.join(base, f"{len(backends)}.sock")
        backends.append(subprocess.Popen([_backend_binary(), "--socket", sock],
                                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        deadline = time.monotonic() + 10.0
        while not os.path.lexists(sock) and time.monotonic() < deadline:
            time.sleep(0.05)
        monkeypatch.setenv("SPECTRA_SOCKET", sock)

    def end():
        backends[-1].kill()
        backends[-1].wait()

    try:
        start()
        sp.plot([1, 2, 3])
        old = sp.gcf()
        for again in (lambda: sp.plot([1, 2, 3]), sp.figure, lambda: sp.subplot(2, 1, 1),
                      lambda: sp.xlabel("t"), sp.tab):
            end()
            start()
            with pytest.warns(RuntimeWarning, match="backend ended"):
                again()
            sp.plot([1, 2, 3])   # no second warning
            assert sp.gcf()._session.list_figures() == [f.id for f in state._figures]
        with pytest.raises(sp.ConnectionError, match="new Session"):
            old.subplot(1, 1, 1)
    finally:
        state.shutdown()
        end()


def test_a_session_starts_a_backend_and_the_next_one_finds_it(monkeypatch):
    """Session() without a socket: the runtime directory is all both sides know."""
    if _backend_binary() is None:
        pytest.skip("spectra-backend not built")
    from spectra import _launcher

    base = tempfile.mkdtemp(prefix="spx")
    for name in ("TMP", "TEMP", "TMPDIR"):
        monkeypatch.setenv(name, base)
    for name in ("XDG_RUNTIME_DIR", "SPECTRA_SOCKET", "SPECTRA_TRANSPORT", "SPECTRA_DEBUG_LOG"):
        monkeypatch.delenv(name, raising=False)
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", _backend_binary())
    monkeypatch.setattr(tempfile, "tempdir", base)
    with Session() as first:
        fig = first.figure("found")
        assert os.path.dirname(first._socket_path) == _launcher._runtime_socket_dir()
        with Session() as second:
            assert second._socket_path == first._socket_path
        assert first.list_figures() == [fig.id]
    # Nobody uses the backend any more: it ends, and takes its files along.
    deadline = time.monotonic() + 15.0
    left = None
    while left != [] and time.monotonic() < deadline:
        left = [name for _, _, names in os.walk(base) for name in names]
        time.sleep(0.1)
    assert left == []


@pytest.fixture(params=["backend", "local"])
def session(request):
    """The same requests, answered by a backend process and by this process."""
    if request.param == "backend":
        yield request.getfixturevalue("backend_session")
        return
    if _embed_library() is None:
        pytest.skip("libspectra_embed not built")
    with Session(transport="local") as s:
        yield s


def _doc(session, figure_id):
    """Figure @p figure_id as the backend holds it: decode_document's keys plus
    "data" ({series index: the decoded SeriesData with the sample blocks applied
    in order: append=False replaces, append=True extends each sample vector}),
    "live_fps" and "window_group"."""
    resp = session._get_document(figure_id, samples=True)
    out = decode_document(resp["doc"])
    data = {}
    for index, append, block in resp["samples"]:
        sample = decode_samples(block)
        values = sample["samples"][1]
        for axis in ("x", "y"):   # doubles come in a field of their own
            if values.get(axis + "64"):
                values[axis] = values.pop(axis + "64")
        if append and index in data:
            current = data[index]
            for key, value in sample["samples"][1].items():
                if isinstance(value, list):
                    current["samples"][1][key].extend(value)
        else:
            data[index] = sample
    out["data"] = data
    out["live_fps"] = resp["live_fps"]
    out["window_group"] = resp["window_group"]
    return out


def _xy(data):
    """One series' decoded SeriesData -> absolute (x, y) pairs."""
    _table_name, values = data["samples"]
    ox, oy = data.get("x_offset", 0.0), data.get("y_offset", 0.0)
    return [(x + ox, y + oy) for x, y in zip(values["x"], values["y"])]


def _close(a, b, tol=1e-5):
    return all(math.isclose(p, q, rel_tol=tol, abs_tol=tol) for p, q in zip(a, b))


def test_series_data_round_trips(session):
    fig = session.figure(title="IPC round trip")
    ax = fig.subplot(1, 1, 1)
    x = [0.0, 0.5, 1.0, 1.5, 2.0]
    y = [3.25, -1.0, 0.0, 1e-3, 42.0]
    line = ax.line(x, y, label="signal")
    pts = ax.scatter([10.0, 20.0], [-5.5, 7.75], label="events")

    f = _doc(session, fig.id)
    assert f["figure"]["tab_title"] == "IPC round trip"
    assert [s["series"].get("label", "") for s in f["series"]] == ["signal", "events"]
    sig, ev = f["series"]
    assert sig["kind"][0] == "LineState" and ev["kind"][0] == "ScatterState"
    assert len(f["data"][0]["samples"][1]["x"]) == len(x)
    pairs = _xy(f["data"][0])
    assert len(pairs) == len(x)
    for (px, py), ex, ey in zip(pairs, x, y):
        assert _close((px, py), (ex, ey)), (px, py, ex, ey)
    assert _close([c for p in _xy(f["data"][1]) for c in p], [10.0, -5.5, 20.0, 7.75])

    # Replacing and appending data reaches the model too.
    line.set_data([1.0, 2.0], [9.0, 8.0])
    pts.append([30.0], [1.25])
    f = _doc(session, fig.id)
    assert _close([c for p in _xy(f["data"][0]) for c in p], [1.0, 9.0, 2.0, 8.0])
    assert len(f["data"][1]["samples"][1]["x"]) == 3
    assert _close(_xy(f["data"][1])[-1], (30.0, 1.25))


def test_large_epoch_values_keep_precision(session):
    """Epoch-second timestamps survive the trip without float32 rounding."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t0 = 1_700_000_000.0
    x = [t0, t0 + 0.25, t0 + 0.5]
    ax.line(x, [1.0, 2.0, 3.0], label="epoch")
    f = _doc(session, fig.id)
    assert len(f["series"]) == 1
    xs = [p[0] for p in _xy(f["data"][0])]
    # Differences of a quarter second must be preserved (float32 alone has
    # 128 s resolution at this magnitude).
    assert math.isclose(xs[1] - xs[0], 0.25, abs_tol=1e-3), xs
    assert math.isclose(xs[0], t0, rel_tol=0.0, abs_tol=1e-3), xs
    assert _close([p[1] for p in _xy(f["data"][0])], [1.0, 2.0, 3.0])


def test_streamed_epoch_values_keep_precision(session):
    """append() into an empty series picks an origin from the first point."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    live = ax.line([], [], label="live")
    t0 = 1_700_000_000.0
    live.append([t0, t0 + 0.1], [5.0, 6.0])
    live.append([t0 + 0.2], [7.0])
    f = _doc(session, fig.id)
    assert len(f["series"]) == 1
    assert len(f["data"][0]["samples"][1]["x"]) == 3
    xs = [p[0] for p in _xy(f["data"][0])]
    assert all(math.isclose(a, b, rel_tol=0.0, abs_tol=1e-3) for a, b in zip(xs, [t0, t0 + 0.1, t0 + 0.2])), xs
    assert _close([p[1] for p in _xy(f["data"][0])], [5.0, 6.0, 7.0])

    # Replacing with small values drops the origin again.
    live.set_data([0.0, 1.0], [2.0, 3.0])
    f = _doc(session, fig.id)
    data = f["data"][0]
    assert data.get("x_offset", 0.0) == 0.0 and data.get("y_offset", 0.0) == 0.0
    assert _close([c for p in _xy(data) for c in p], [0.0, 2.0, 1.0, 3.0])


def test_numpy_epoch_values_keep_precision(session):
    np = pytest.importorskip("numpy")
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t = 1_700_000_000.0 + np.arange(4, dtype=np.float64) * 0.05
    ax.line(t, np.array([1.0, 2.0, 3.0, 4.0]), label="np")
    f = _doc(session, fig.id)
    xs = [p[0] for p in _xy(f["data"][0])]
    assert all(math.isclose(a, b, rel_tol=0.0, abs_tol=1e-3) for a, b in zip(xs, t.tolist())), xs


@pytest.mark.parametrize("kind", ["line", "scatter"])
def test_epoch_milliseconds_are_exact_in_the_backend(session, kind):
    """24 hours after the first sample at 1 kHz: float32 offsets merged there."""
    t = [1.7e9] + [1.7e9 + 86400.0 + i * 1e-3 for i in range(200)]
    y = [0.1 * i for i in range(len(t))]
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    getattr(ax, kind)(t, y)
    streamed = getattr(ax, kind)([], [])
    streamed.append(t[:50], y[:50])
    streamed.append(t[50:], y[50:])
    data = _doc(session, fig.id)["data"]
    assert _xy(data[0]) == list(zip(t, y))
    assert _xy(data[1]) == list(zip(t, y))


def test_axes_and_series_properties_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    line = ax.line([0.0, 1.0], [0.0, 1.0], label="before")
    ax.set_xlim(-2.0, 8.5)
    ax.set_ylim(-1.0, 3.0)
    ax.set_xlabel("time (s)")
    ax.set_ylabel("volts")
    ax.set_title("Battery")
    ax.grid(True)
    line.set_label("after")
    line.set_color(0.25, 0.5, 0.75, 1.0)
    line.set_line_width(3.5)
    line.set_visible(False)

    f = _doc(session, fig.id)
    a = f["axes"][0]["axes"][1]
    xl, yl = a["x_limits"], a["y_limits"]
    assert _close((xl["lower"], xl["upper"]), (-2.0, 8.5))
    assert _close((yl["lower"], yl["upper"]), (-1.0, 3.0))
    assert (a.get("xlabel", ""), a.get("ylabel", ""), a.get("title", "")) == ("time (s)", "volts", "Battery")
    assert a.get("grid", True) is True
    (s,) = f["series"]
    assert s["series"].get("label", "") == "after"
    member, color = s["series"]["color"]
    assert member == "ExplicitColor"
    rgba = color["rgba"]
    assert _close((rgba["r"], rgba["g"], rgba["b"], rgba["a"]), (0.25, 0.5, 0.75, 1.0))
    assert math.isclose(s["kind"][1].get("width", 2), 3.5)
    assert s["series"]["visible"] is False


def _rounded(value):
    """@p value with its numbers to 12 digits: the last ones differ between maths libraries."""
    if isinstance(value, dict):
        return {k: _rounded(v) for k, v in value.items()}
    if isinstance(value, list):
        return [_rounded(v) for v in value]
    return float(f"{value:.12g}") if isinstance(value, float) else value


def _check_golden(name, value):
    """@p value (as JSON) equals tests/data/@p name.  The goldens hold what the
    old REQ_UPDATE_PROPERTY / REQ_UPDATE_BATCH requests left in the backend,
    recorded at protocol 1.2 when both kinds were sent and compared (but for
    legend(), which did nothing then).  With
    SPECTRA_UPDATE_GOLDEN=1 the file is rewritten instead."""
    path = os.path.join(os.path.dirname(__file__), "data", name)
    value = json.loads(json.dumps(value, sort_keys=True))
    if os.environ.get("SPECTRA_UPDATE_GOLDEN"):
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(value, f, indent=1, sort_keys=True)
            f.write("\n")
        return
    with open(path, encoding="utf-8") as f:
        assert _rounded(value) == _rounded(json.load(f)), "differs from tests/data/" + name


def test_set_properties_gives_the_recorded_figure(session):
    """The setters send REQ_SET_PROPERTIES and leave the backend's figure as
    the old requests did."""
    sent = []
    request = session._request

    def spy(msg_type, payload=b""):
        sent.append(msg_type)
        return request(msg_type, payload)

    def make():
        fig = session.figure()
        ax = fig.subplot(1, 1, 1)
        a = ax.line([0.0, 1.0], [0.0, 1.0], label="a")
        b = ax.line([0.0, 1.0], [1.0, 2.0], label="b")
        c = ax.line([0.0, 1.0], [2.0, 3.0], label="c")
        box = session.figure().subplot3d(1, 1, 1)
        box._add_series_3d("line3d", [0.0, 1.0], [0.0, 1.0], [0.0, 1.0])
        del sent[:]
        ax.set_xlabel("x")
        ax.set_ylabel("y")
        ax.set_title("t")
        ax.grid(False)
        a.set_label("first")
        a.set_color(0.25, 0.5, 0.75, 1.0)
        b.set_color_letter("r")
        c.set_palette_index(3)
        b.set_visible(False)
        c.set_opacity(0.5)
        ax.set_xlim(-2.0, 8.5)
        x_only = _doc(session, fig.id)   # the y range as set_xlim left it
        ax.set_ylim(-1.0, 3.0)
        a.set_line_width(3.5)
        box.set_xlim(-4.0, 4.0)
        box.set_ylim(-3.0, 3.0)
        kinds = set(sent) - {P.REQ_GET_DOCUMENT}
        return kinds, x_only, _doc(session, fig.id), _doc(session, box._figure_id)

    session._request = spy
    try:
        kinds, *new = make()
    finally:
        session._request = request
    assert kinds == {P.REQ_SET_PROPERTIES}
    _check_golden("set_properties_doc_golden.json", new)
    x_only, doc, box = new
    labels = [s["series"].get("label", "") for s in doc["series"]]
    assert labels == ["first", "b", "c"]
    assert doc["series"][1]["series"]["visible"] is False

    def limits(f, keys=("x_limits", "y_limits")):
        a = f["axes"][0]["axes"][1]
        return [a[k][e] for k in keys for e in ("lower", "upper")]

    # set_xlim alone leaves y autoscaled (no y_limits, as in the golden).
    assert _close(limits(x_only, ("x_limits",)), (-2.0, 8.5))
    assert _close(limits(doc), (-2.0, 8.5, -1.0, 3.0))
    assert math.isclose(doc["series"][0]["kind"][1].get("width", 2), 3.5)
    assert _close(limits(box), (-4.0, 4.0, -3.0, 3.0))


def test_show_axes_reaches_the_figure(session):
    """2D and 3D, by itself and in a batch; and back."""
    flat = session.figure()
    a, b = flat.subplot(1, 2, 1), flat.subplot(1, 2, 2)
    solid = session.figure()
    box = solid.subplot3d(1, 1, 1)
    # A document leaves out what is at its default (visible).
    shown = lambda fig: [cell["axes"][1].get("axes_visible", True)   # noqa: E731
                         for cell in _doc(session, fig.id)["axes"]]
    assert (shown(flat), shown(solid)) == ([True, True], [True])
    a.show_axes(False)
    box.show_axes(False)
    with b.batch() as batch:
        batch.show_axes(False)
    assert (shown(flat), shown(solid)) == ([False, False], [False])
    a.show_axes()
    assert shown(flat) == [True, False]


def test_set_line_width_without_a_width_is_an_error(session):
    """Only line series have a width: a scatter says so, and sends nothing."""
    ax = session.figure().subplot(1, 1, 1)
    dots = ax.scatter([0.0, 1.0], [0.0, 1.0])
    sent = []
    request = session._request
    session._request = lambda t, p=b"": (sent.append(t), request(t, p))[1]
    try:
        with pytest.raises(TypeError, match="'scatter' series has no line width"):
            dots.set_line_width(4.0)
        with pytest.raises(ValueError, match="palette index"):
            dots.set_palette_index(1000000)
    finally:
        session._request = request
    assert sent == []


def test_every_setter_by_id_gives_the_recorded_figures(session):
    """Every setter that sets a document property sends REQ_SET_PROPERTIES (or
    the request for what is not a property) and leaves the backend's figures
    as the old requests did."""
    sent = []
    request = session._request

    def spy(msg_type, payload=b""):
        sent.append(msg_type)
        return request(msg_type, payload)

    def make():
        fig = session.figure()
        ax = fig.subplot(1, 2, 1)
        line = ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 0.5], label="line")
        dots = ax.scatter([0.0, 1.0], [1.0, 2.0], label="dots")
        bars = ax.bar(["a", "b"], [1.0, 2.0])
        other = fig.subplot(1, 2, 2)
        heat = other.heatmap([[1.0, 2.0], [3.0, 4.0]], col_names=["c1", "c2"], row_names=["r1", "r2"])
        box_fig = session.figure()
        box = box_fig.subplot3d(1, 1, 1)
        l3 = box._add_series_3d("line3d", [0.0, 1.0], [0.0, 1.0], [0.0, 1.0])
        s3 = box._add_series_3d("scatter3d", [0.0, 1.0], [1.0, 0.0], [0.5, 0.5])
        surf = box._add_series_3d("surface", [0.0, 1.0, 0.0, 1.0], [0.0, 0.0, 1.0, 1.0],
                                  [0.0, 1.0, 1.0, 2.0])
        del sent[:]

        fig.title = "tab"
        box_fig.title = "box"   # else its default name depends on the figures before it
        fig.suptitle("sup")
        fig.set_layout(constrained=False, sharex="col")
        ax.set_xscale("log")
        ax.set_yscale("sqrt")
        ax.set_bar_mode("stacked")
        ax.set_xaxis_datetime(True)
        ax.set_yaxis_datetime(False)
        ax.set_xticks([0.0, 2.5, 5.0], ["lo", "mid", ""])
        ax.set_yticks([])
        other.set_yticks([1.0])
        other.set_yticks(None)
        ax.colorbar(True, label="cb")
        ax.legend(True)
        line.set_marker_size(7.5)
        line.set_line_style("--")
        line.set_marker_style("o")
        line.set_draw_style("steps-mid")
        line.set_dense_mode("exact")
        dots.set_marker_size(3.0)
        dots.set_colormap("RdBu_r")
        dots.set_colormap_range(0.0, 2.0)
        dots.set_colormap(["red", (0.0, 0.0, 1.0)])
        bars.set_line_style(":")
        heat.set_colormap("grey")
        box.set_zlim(-1.0, 1.0)
        box.set_light_mode("headlight")
        box.set_light_angles(30.0, 45.0)
        box.set_fog(0.4)
        box.colorbar(True)
        l3.set_depth_shade(True)
        s3.set_depth_shade(False)
        s3.set_marker_size(2.0)
        surf.set_show_edges(True, (1.0, 0.0, 0.0))
        surf.set_contour_projection(True, 12)
        surf.set_colormap("plasma")
        surf.set_colormap_range(-1.0, 1.0)
        surf.set_colormap_range()
        with other.batch() as b:
            b.set_xlim(-1.0, 3.0)
            b.set_ylim(0.0, 2.0)
            b.set_xlabel("bx")
            b.set_ylabel("by")
            b.set_title("bt")
            b.grid(True)
            b.legend(False)
        # Not properties: a style sheet, annotations, samples beside the
        # document, a knob.
        box_fig.apply_style("paper")
        note = ax.text(1.0, 2.0, "note", color=(0.1, 0.2, 0.3, 1.0), ha="center")
        note.set_arrow(1.5, 0.5)
        note.set_bbox({"pad": 6.0, "edgecolor": (1.0, 0.0, 0.0, 1.0)})
        note.set_halo((0.0, 0.0, 0.0, 0.5), width=3.0)
        note.set_rotation(30.0)
        note.set_text("edited")
        plain = ax.text(0.5, 0.5, "plain", fontsize=14.0)
        plain.set_halo(True)   # no colour: the one set before stays
        plain.set_visible(False)
        gone = other.text(0.0, 0.0, "gone")
        other.clear_annotations()
        other.text(0.2, 0.3, "after clear")
        del gone
        dots.set_color_values([0.5, 1.5])
        line.set_data([1.7e9, 1.7e9 + 1.0, 1.7e9 + 2.0], [0.0, 1.0, 0.5])   # sends an origin
        session._add_knob(fig.id, "gain", 0.5, 0.0, 1.0)
        kinds = set(sent) - {P.REQ_GET_DOCUMENT}
        return kinds, _doc(session, fig.id), _doc(session, box_fig.id)

    session._request = spy
    try:
        kinds, *new = make()
    finally:
        session._request = request
    assert kinds == {
        P.REQ_SET_PROPERTIES, P.REQ_APPLY_STYLE, P.REQ_ADD_ANNOTATION,
        P.REQ_CLEAR_ANNOTATIONS, P.REQ_SET_COLOR_VALUES, P.REQ_SET_SAMPLES,
        P.REQ_ADD_KNOB,
    }

    # Documents hold no figure ids, so there is nothing to strip.
    _check_golden("every_setter_doc_golden.json", new)
    flat = new[0]
    a0, a1 = (cell["axes"][1] for cell in flat["axes"])
    assert (a1.get("xlabel"), a1.get("ylabel"), a1.get("title")) == ("bx", "by", "bt")
    xl, yl = a1["x_limits"], a1["y_limits"]
    assert _close((xl["lower"], xl["upper"]), (-1.0, 3.0))
    assert _close((yl["lower"], yl["upper"]), (0.0, 2.0))
    assert a0["xticks"]["positions"] == [0.0, 2.5, 5.0]
    assert flat["data"][0].get("x_offset", 0.0) > 1.0e9   # the origin set_data sent
    assert flat["figure"]["legend_visible"] is False


def test_legend_false_hides_the_legend(easy):
    import spectra as sp
    import spectra.pyplot as plt

    sp.plot([0, 1], [0, 1], label="alpha")
    figure = lambda: _doc(sp.gcf()._session, sp.gcf()._id)["figure"]   # noqa: E731
    assert figure().get("legend_visible", True) is True
    sp.legend(False)
    assert figure()["legend_visible"] is False
    plt.legend()
    assert figure().get("legend_visible", True) is True


def test_a_failed_call_leaves_no_series_in_the_backend(easy):
    import spectra as sp

    sp.plot([0, 1], [0, 1], label="first")
    for call in (lambda: sp.gca().line(["a", "b"], [1, 2], label="ghost"),
                 lambda: sp.imshow([[1, 2], [3, 4]], cmap="nope", label="ghost"),
                 lambda: sp.scatter([1, 2], [1, 2], c=[1, 2], cmap="nope", label="ghost")):
        with pytest.raises(ValueError):
            call()
    sp.plot([0, 1], [1, 0], label="second")
    series = _doc(sp.gcf()._session, sp.gcf()._id)["series"]
    assert [s["series"]["label"] for s in series] == ["first", "second"]


def test_property_changes_in_one_request_stop_at_the_first_refused(session):
    """Several changes in one REQ_SET_PROPERTIES: the ones before a refused
    change are applied, the error names it."""
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0], [1.0, 2.0])
    with pytest.raises(BackendError) as err:
        session._set_properties_batch([
            (fig.id, P.NODE_AXES, 0, "AxesState", {"title": "applied"}),
            (fig.id, P.NODE_AXES, 4, "AxesState", {"title": "no such axes"}),
            (fig.id, P.NODE_AXES, 0, "AxesState", {"title": "not applied"}),
        ])
    assert err.value.code == 400
    assert "Change 1 of 3" in str(err.value)
    f = _doc(session, fig.id)
    assert f["axes"][0]["axes"][1].get("title", "") == "applied"


def test_set_properties_sends_structs_tables_and_vectors(session):
    """The encoder writes every kind of field the schema has."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0], [1.0, 2.0])
    session._set_properties(fig.id, P.NODE_AXES, 0, "AxesState", {
        "x_limits": (-1.0, 5.0),                                   # struct
        "xticks": {"positions": [0.0, 2.5, 5.0],                  # table of vectors
                   "labels": ["lo", "mid", "hi"]},
        "tick_color": {"r": 0.5, "g": 0.25, "b": 0.0, "a": 1.0},  # inline struct
        "tick_direction": "In",                                   # enum by name
    })
    a = _doc(session, fig.id)["axes"][0]["axes"][1]
    xl = a["x_limits"]
    assert _close((xl["lower"], xl["upper"]), (-1.0, 5.0))
    ticks = a.get("xticks")   # set: the table is there
    assert ticks is not None and ticks.get("positions") == [0.0, 2.5, 5.0]
    assert ticks.get("labels") == ["lo", "mid", "hi"]


def test_set_properties_refusals_say_why(session):
    from spectra import BackendError
    from spectra import _codec as codec
    from spectra import _doc_encode

    fig = session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [1.0, 2.0])
    props, state = _doc_encode.state_and_ids("SeriesState", {"label": "x"})
    with pytest.raises(BackendError) as err:
        session._request(P.REQ_SET_PROPERTIES, codec.encode_req_set_properties(
            fig.id, P.NODE_SERIES, 7, props, state))
    assert err.value.code == 400
    assert "no series 7" in str(err.value)
    with pytest.raises(BackendError) as err:
        session._request(P.REQ_SET_PROPERTIES, codec.encode_req_set_properties(
            fig.id, P.NODE_SERIES, 0, [999], state))
    assert "property ID" in str(err.value)
    with pytest.raises(_doc_encode.DocStateError):
        _doc_encode.state_and_ids("SeriesState", {"no_such_field": 1})


def test_draw_style_and_annotation_style_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    line = ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 0.5])
    line.set_draw_style("steps-post")
    line.set_dense_mode("density")
    ax.text(1.0, 0.5, "boxed", bbox=True, rotation=30)
    ax.text(0.5, 0.5, "plain")

    f = _doc(session, fig.id)
    kind = f["series"][0]["kind"]
    assert kind[0] == "LineState"
    assert kind[1].get("draw_style", "Default") == "StepsPost"
    assert kind[1].get("dense_mode", "Auto") == "Density"
    notes = f["axes"][0]["annotations"]
    assert len(notes) == 2
    assert "box" in notes[0]   # has_bbox
    assert math.isclose(notes[0].get("rotation", 0.0), 30.0)   # rotation
    assert "box" not in notes[1] and notes[1].get("rotation", 0.0) == 0.0  # plain text carries no style


def test_subplots_and_series_removal(session):
    fig = session.figure()
    top = fig.subplot(2, 1, 1)
    bottom = fig.subplot(2, 1, 2)
    top.line([0.0, 1.0], [1.0, 2.0], label="top")
    bottom.line([0.0, 1.0], [5.0, 6.0], label="bottom-a")
    bottom.line([0.0, 1.0], [7.0, 8.0], label="bottom-b")

    f = _doc(session, fig.id)
    assert (f["grid_rows"], f["grid_cols"]) == (2, 1)
    assert len(f["axes"]) == 2
    by_name = {s["series"].get("label", ""): s for s in f["series"]}
    assert by_name["top"]["axes"] == 0
    assert by_name["bottom-a"]["axes"] == 1
    assert by_name["bottom-b"]["axes"] == 1

    bottom.remove_series(0)
    names = [s["series"].get("label", "") for s in _doc(session, fig.id)["series"]]
    assert names == ["top", "bottom-b"], "remove_series(i) addresses the axes' own series"
    with pytest.raises(IndexError):
        bottom.remove_series(5)
    top.remove_series(0)
    assert [s["series"].get("label", "") for s in _doc(session, fig.id)["series"]] == ["bottom-b"]


# ─── Native statistical series, axis scales and export ───────────────────────


def test_native_stats_series_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.bar(["a", "b", "c"], [3.0, 7.0, 5.0], width=0.5, label="bars")
    ax.histogram([1.0, 2.0, 2.5, 9.0], bins=4, density=True, label="hist")
    ax.band([0.0, 1.0], [-1.0, -2.0], [1.0, 2.0], fill_opacity=0.5, label="band")
    ax.stem([0.0, 1.0, 2.0], [4.0, 5.0, 6.0], baseline=1.0, label="stem")

    f = _doc(session, fig.id)
    bar, hist, band, stem = f["series"]
    assert [x["kind"][0] for x in (bar, hist, band, stem)] == [
        "BarState", "HistogramState", "BandState", "StemState"]
    assert bar["series"].get("label", "") == "bars"
    bar_k = bar["kind"][1]
    assert bar_k.get("bar_width", 0.8) == 0.5 and bar_k.get("baseline", 0) == 0.0
    assert bar_k.get("orientation", "Vertical") == "Vertical" and bar_k.get("gradient", False) is False
    assert bar_k.get("categories") == ["a", "b", "c"]
    bar_d = f["data"][0]["samples"][1]
    assert len(bar_d["heights"]) == 3
    assert _close(bar_d["positions"], [0.0, 1.0, 2.0]) and _close(bar_d["heights"], [3.0, 7.0, 5.0])
    hist_k = hist["kind"][1]
    assert hist_k.get("bins", 30) == 4 and hist_k.get("cumulative", False) is False
    assert hist_k.get("density", False) is True and hist_k.get("gradient", False) is False
    assert _close(f["data"][1]["samples"][1]["values"], [1.0, 2.0, 2.5, 9.0])
    band_k = band["kind"][1]
    assert band_k.get("fill_opacity", 0.25) == 0.5 and band_k.get("edge_width", 1) == 1.0
    assert band_k.get("show_edges", True) is True
    band_d = f["data"][2]["samples"][1]
    assert _close(band_d["x"], [0.0, 1.0]) and _close(band_d["lower"], [-1.0, -2.0])
    assert _close(band_d["upper"], [1.0, 2.0])
    stem_k = stem["kind"][1]
    assert stem_k.get("baseline", 0) == 1.0 and stem_k.get("stem_width", 1.5) == 1.5
    assert stem_k.get("show_heads", True) is True
    stem_d = f["data"][3]["samples"][1]
    assert _close(stem_d["x"], [0.0, 1.0, 2.0]) and _close(stem_d["y"], [4.0, 5.0, 6.0])


def test_series_on_a_missing_axes_is_refused(session):
    from spectra import BackendError
    from spectra import _codec as codec

    fig = session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [1.0, 2.0])
    with pytest.raises(BackendError) as err:
        session._request(P.REQ_ADD_SERIES, codec.encode_req_add_series(
            figure_id=fig.id, axes_index=5, series_type="line"))
    assert err.value.code == 400
    assert "no axes 5" in str(err.value)
    assert len(_doc(session, fig.id)["series"]) == 1


def test_append_to_stats_series_is_rejected(session):
    from spectra import BackendError

    fig = session.figure()
    s = fig.subplot(1, 1, 1).bar([1.0], [2.0])
    with pytest.raises(TypeError):
        s.append([2.0], [3.0])
    # A raw append from another client is refused by the backend too.
    from spectra import _codec as codec

    with pytest.raises(BackendError):
        session._request(P.REQ_APPEND_DATA, codec.encode_req_append_data(
            figure_id=fig.id, series_index=s.index, data=[1.0, 2.0]))
    f = _doc(session, fig.id)
    assert len(f["data"][0]["samples"][1]["heights"]) == 1  # payload untouched


def test_axis_scale_and_datetime_round_trip(session):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([1.0, 10.0], [1.0, 100.0])
    ax.set_yscale("log")
    ax.set_xscale("sqrt")
    ax.set_xaxis_datetime(True)
    a = _doc(session, fig.id)["axes"][0]["axes"][1]
    assert (a.get("xscale", "Linear"), a.get("yscale", "Linear")) == ("Sqrt", "Log10")
    assert (a.get("x_datetime", False), a.get("y_datetime", False)) == (True, False)
    ax.set_xscale("linear")
    ax.set_xaxis_datetime(False)
    a = _doc(session, fig.id)["axes"][0]["axes"][1]
    assert (a.get("xscale", "Linear"), a.get("yscale", "Linear")) == ("Linear", "Log10")
    assert (a.get("x_datetime", False), a.get("y_datetime", False)) == (False, False)
    with pytest.raises(ValueError):
        ax.set_yscale("symlog")
    ax3 = fig.subplot3d(1, 1, 1)
    with pytest.raises(ValueError):   # a 3D axes has no scale (the backend refused it too)
        ax3.set_xscale("log")


def test_savefig_writes_png_and_svg(session, tmp_path):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.bar([0.0, 1.0, 2.0], [3.0, 1.0, 2.0])
    ax.set_xlim(-1.0, 3.0)
    ax.set_ylim(0.0, 4.0)
    try:
        png = fig.savefig(str(tmp_path / "out.png"), width=400, height=300)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise
    with open(png, "rb") as f:
        head = f.read(24)
    assert head[:8] == b"\x89PNG\r\n\x1a\n"
    assert int.from_bytes(head[16:20], "big") == 400
    assert int.from_bytes(head[20:24], "big") == 300

    svg = fig.savefig(tmp_path / "out.svg")
    with open(svg, encoding="utf-8") as f:
        assert "<svg" in f.read()

    # Relative paths resolve against the client's working directory.
    cwd = os.getcwd()
    os.chdir(tmp_path)
    try:
        rel = fig.savefig("rel.png")
    finally:
        os.chdir(cwd)
    assert rel == str(tmp_path / "rel.png") and os.path.getsize(rel) > 0

    with pytest.raises(BackendError) as err:
        fig.savefig(tmp_path / "missing" / "x.png")
    assert err.value.code == 400
    assert sorted(p.name for p in tmp_path.iterdir()) == ["out.png", "out.svg", "rel.png"]


def _video_frames(path, width, height):
    """The frames of a video, each as rows of grey values."""
    from spectra import _record

    raw = subprocess.run(
        [_record.find_ffmpeg(), "-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", "gray",
         "-"], check=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE).stdout
    size = width * height
    return [[raw[at + y * width:at + (y + 1) * width] for y in range(height)]
            for at in range(0, len(raw), size)]


def _needs_video(fig, tmp_path):
    from spectra import _record

    try:
        _record.find_ffmpeg()
    except RuntimeError:
        pytest.skip("ffmpeg not installed")
    try:
        fig.savefig(tmp_path / "probe.png", width=64, height=48)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise


def test_record_saves_the_figure_as_it_changes(session, tmp_path):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    line = ax.line([0.0, 1.0], [0.0, 0.0])
    line.set_color(0.0, 0.0, 0.0)
    line.set_line_width(8.0)
    ax.grid(False)
    ax.set_xlim(0.0, 1.0)
    ax.set_ylim(-1.0, 6.0)
    _needs_video(fig, tmp_path)

    out = fig.record(tmp_path / "up.mp4", lambda t: line.set_data([0.0, 1.0], [10 * t] * 2),
                     duration=0.6, fps=10, width=320, height=240)

    frames = _video_frames(out, 320, 240)
    assert len(frames) == 6
    # The darkest row in the middle of the plot is the line: it moves up by one step a frame.
    rows = [min(range(30, 190), key=lambda y: rows[y][160]) for rows in frames]
    steps = [a - b for a, b in zip(rows, rows[1:])]
    assert min(steps) > 10 and max(steps) - min(steps) <= 2, rows


def test_the_easy_api_records_without_a_window(monkeypatch, tmp_path):
    if _embed_library() is None:
        pytest.skip("libspectra_embed not built")
    import spectra as sp
    from spectra import _easy

    monkeypatch.setenv("SPECTRA_TRANSPORT", "local")
    monkeypatch.setenv("SPECTRA_DISPLAY", "inline")
    _easy._state.shutdown()
    try:
        sp.ylim(-1.5, 1.5)
        _needs_video(sp.gcf(), tmp_path)
        size = {"width": 320, "height": 240}
        # A returned number is appended at the time of the frame, and the view follows it.
        out = sp.record(tmp_path / "sine.mp4", lambda t: math.sin(t), duration=2.0, fps=5, **size)
        figure = sp.gcf()
        points = _xy(_doc(figure._session, figure.id)["data"][0])
        assert len(points) == 10
        assert _close([c for p in points for c in p],
                      [c for i in range(10) for c in (i / 5, math.sin(i / 5))])
        frames = _video_frames(out, **size)
        assert len(frames) == 10 and frames[0] != frames[-1]

        # The callback gets the axes, also those of a 3D plot.
        sp.figure()
        ball = sp.scatter3([0.0, 1.0], [0.0, 1.0], [0.0, 1.0])
        seen = []

        def turn(t, dt, ax):
            seen.append((t, dt))
            ax.set(camera_azimuth=90.0 * t)

        out = sp.record(tmp_path / "turn.gif", turn, duration=0.5, fps=10, **size)
        assert seen == [(pytest.approx(i / 10), pytest.approx(0.1)) for i in range(5)]
        frames = _video_frames(out, **size)
        assert len(frames) == 5 and frames[0] != frames[-1]
        with pytest.raises(TypeError, match="3D"):
            sp.record(tmp_path / "no.mp4", lambda t: t, duration=0.5)
        assert ball is not None
    finally:
        _easy._state.shutdown()


def test_line_and_marker_style_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    plain = ax.line([0.0, 1.0], [1.0, 2.0])
    fmt = ax.line([0.0, 1.0], [2.0, 3.0])
    fmt.set_format("r--o")
    markers = ax.line([0.0, 1.0], [3.0, 4.0])
    markers.set_format("g^")
    kw = ax.scatter([0.0, 1.0], [4.0, 5.0])
    kw.set_marker_style("square")
    plain2 = ax.line([0.0, 1.0], [5.0, 6.0])
    plain2.set_line_style("dashdot")

    series = _doc(session, fig.id)["series"]
    styles = [(se["series"].get("line_style", "Solid"), se["series"].get("marker_style", "None"))
              for se in series]
    assert styles == [
        ("Solid", "None"),                # untouched: the series type's defaults
        ("Dashed", "Circle"),             # "r--o"
        ("None", "TriangleUp"),           # "g^": markers only
        ("Solid", "Square"),
        ("DashDot", "None"),
    ]


def test_figure_renders_inline_png(session, tmp_path):
    from spectra import BackendError
    from spectra import _inline

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 0.5]).set_format("r--o")
    try:
        fig.savefig(tmp_path / "probe.png", width=64, height=48)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise
    png = fig._repr_png_()
    assert png is not None and png[:8] == b"\x89PNG\r\n\x1a\n"
    # Default-sized figures render at the inline size.
    assert int.from_bytes(png[16:20], "big") == _inline._settings.width
    assert int.from_bytes(png[20:24], "big") == _inline._settings.height


def test_large_numpy_series_round_trips_quickly(session):
    np = pytest.importorskip("numpy")

    n = 1_000_000
    x = np.linspace(0.0, 10.0, n)
    y = np.sin(x)
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t0 = time.perf_counter()
    ax.line(x, y)
    elapsed = time.perf_counter() - t0
    f = _doc(session, fig.id)
    assert len(f["data"][0]["samples"][1]["x"]) == n
    # 1M points used to take ~1.5 s in Python alone; vectorised it is ~0.1 s.
    assert elapsed < 5.0


def test_anim_stop_turns_live_redraw_off(session):
    from spectra._animation import BackendAnimator

    fig = session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [0.0, 1.0])
    anim = BackendAnimator(session, fig.id, fps=30)
    anim.start()
    assert _doc(session, fig.id)["live_fps"] == pytest.approx(30.0)
    # REQ_ANIM_STOP used to get no reply, so stop() hung until the IPC timeout.
    t0 = time.perf_counter()
    anim.stop()
    assert time.perf_counter() - t0 < 2.0
    assert _doc(session, fig.id)["live_fps"] == 0.0


def test_a_frame_pacer_keeps_its_rate(session):
    """Windows rounds a wait up to its next clock tick, 15.6 ms apart, unless it is
    asked for a finer clock: 30 fps ran at 21."""
    from spectra import FramePacer

    pacer = FramePacer(fps=100)
    frames = sorted(pacer.pace(session) for _ in range(31))
    assert frames[15] < 0.0135


def test_topic_subscription_follows_data(backend_session):
    from spectra import _codec as codec
    from spectra.topic import Publisher

    pub = Publisher("it/follow", socket=backend_session._socket_path, auto_launch=False)
    try:
        fig = backend_session.figure()
        ax = fig.subplot(1, 1, 1)
        payload = codec.encode_req_subscribe_topic("it/follow", fig.id, 0)
        backend_session._request(P.REQ_SUBSCRIBE_TOPIC, payload)
        for i in range(50):
            pub.publish(i * 0.1, 10.0 + i)
        # Only the backend sees topic data, so it must fit the axes. The view
        # used to stay at the 0..1 default.
        deadline = time.monotonic() + 5.0
        while True:
            a = _doc(backend_session, fig.id)["axes"][0]["axes"][1]
            xl = a.get("x_limits", {"lower": 0.0, "upper": 1.0})
            yl = a.get("y_limits", {"lower": 0.0, "upper": 1.0})
            if xl["upper"] > 4.0 or time.monotonic() > deadline:
                break
            time.sleep(0.05)
        assert xl["lower"] < 0.0 < 4.9 < xl["upper"]
        assert yl["lower"] < 10.0 and 59.0 < yl["upper"] < 70.0

        # Limits set by the client stop the axes following the topic.
        ax.set_ylim(-1.0, 1.0)
        pub.publish(5.0, 500.0)
        time.sleep(0.3)
        yl = _doc(backend_session, fig.id)["axes"][0]["axes"][1]["y_limits"]
        assert (yl["lower"], yl["upper"]) == (-1.0, 1.0)
    finally:
        pub.close()


def test_scatter_color_values_round_trip_and_render(session, tmp_path):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    xs = [float(i) for i in range(20)]
    pts = ax.scatter(xs, xs)
    pts.set_marker_size(14.0)
    pts.set_color_values(xs)
    pts.set_colormap("viridis")
    ax.set_xlim(-1.0, 20.0)
    ax.set_ylim(-1.0, 20.0)

    f = _doc(session, fig.id)
    se = f["series"][0]
    assert f["data"][0]["samples"][1]["color_values"] == xs
    assert se["kind"][1].get("colormap") is not None   # set (viridis)

    try:
        png = fig.savefig(str(tmp_path / "c.png"), width=400, height=400)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise
    Image = pytest.importorskip("PIL.Image")
    img = Image.open(png).convert("RGB")
    # Viridis runs from purple (low values, bottom left) to yellow (top right).
    colors = img.getcolors(400 * 400)
    yellowish = sum(n for n, (r, g, b) in colors if r > 180 and g > 180 and b < 100)
    purplish = sum(n for n, (r, g, b) in colors if r > 50 and b > 70 and g < 40)
    assert yellowish > 20 and purplish > 20

    # A colorbar takes a strip on the right of the plot.
    ax.colorbar(True)
    assert _doc(session, fig.id)["axes"][0]["axes"][1].get("colorbar_visible", False) is True
    bar = Image.open(fig.savefig(str(tmp_path / "cb.png"), width=400, height=400)).convert("RGB")
    # The low (purple) end of the bar sits right of the plot, where the plot
    # without a colorbar only has background.
    def purple_in_strip(im):
        strip = im.crop((305, 290, 330, 340)).getcolors(25 * 50)
        return sum(n for n, (r, g, b) in strip if r > 50 and b > 70 and g < 40)

    assert purple_in_strip(bar) > 50
    assert purple_in_strip(img) == 0

    pts.set_color_values(None)
    assert _doc(session, fig.id)["data"][0]["samples"][1].get("color_values", []) == []


def test_fixed_ticks_round_trip_and_validate(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t0 = 1.7e9
    ax.set_xticks([t0, t0 + 0.5, t0 + 1.0], ["start", "", "end"])
    a = _doc(session, fig.id)["axes"][0]["axes"][1]
    ticks = a["xticks"]   # set: the Ticks table is there
    assert ticks is not None and ticks.get("positions") == [t0, t0 + 0.5, t0 + 1.0]
    assert ticks.get("labels") == ["start", " ", "end"]
    ax.set_xticks([])
    a = _doc(session, fig.id)["axes"][0]["axes"][1]
    assert a["xticks"] is not None and not a["xticks"].get("positions")
    assert not a["xticks"].get("labels")
    ax.set_xticks(None)
    assert _doc(session, fig.id)["axes"][0]["axes"][1].get("xticks") is None
    with pytest.raises(ValueError):
        ax.set_xticks([0, 1], ["only one"])


def test_twinx_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 2, 1)
    other = fig.subplot(1, 2, 2)
    tw = ax.twinx()
    assert tw.twin_host is ax and ax.twin is tw
    assert ax.twinx() is tw and tw.twinx() is tw
    assert tw.index not in (ax.index, other.index)
    ax.set_xlim(2.0, 4.0)
    tw.set_ylim(10.0, 20.0)
    tw.set_ylabel("right")
    tw.set_title("shared title")   # goes to the host
    # Document order: by grid cell, a host followed by its twin.
    axes = _doc(session, fig.id)["axes"]
    assert [(e["cell"], e["twin_of"]) for e in axes] == [(0, -1), (-1, 0), (1, -1)]
    ax_st, tw_st = axes[0]["axes"][1], axes[1]["axes"][1]
    assert (tw_st["x_limits"]["lower"], tw_st["x_limits"]["upper"]) == (2.0, 4.0)
    assert (tw_st["y_limits"]["lower"], tw_st["y_limits"]["upper"]) == (10.0, 20.0)
    assert tw_st.get("ylabel") == "right"
    assert ax_st.get("title") == "shared title"
    tw.set_xlim(5.0, 6.0)   # a twin's x axis is its host's
    axes = _doc(session, fig.id)["axes"]
    assert axes[0]["axes"][1]["x_limits"] == {"lower": 5.0, "upper": 6.0}
    assert axes[1]["axes"][1]["x_limits"] == {"lower": 5.0, "upper": 6.0}


def test_grid_series_round_trip(session):
    """imshow / heatmap / contour / contourf reach the model as native document
    state and SeriesData samples (src/doc/schema/doc_state.fbs)."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    img = ax.imshow([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]], cmap="magma", vmin=0.0)
    heat = ax.heatmap([[1, 2], [3, 4]], col_names=["a", "b"], row_names=["x", "y"],
                      decimals=1)
    xs, ys = [0.0, 1.0, 2.0], [10.0, 20.0]
    con = ax.contour([[0, 1, 2], [1, 2, 3]], xs, ys, levels=[0.5, 1.5])
    filled = ax.contourf([[0, 1], [2, 3]], levels=4)
    rgb = ax.imshow([[[255, 0, 0], [0, 255, 0]]])

    f = _doc(session, fig.id)
    by_index = {s.index: f["series"][s.index] for s in (img, heat, con, filled, rgb)}

    d = by_index[img.index]
    assert d["kind"][0] == "ImageState"
    im = f["data"][img.index]["samples"][1]
    assert [im["cols"], im["rows"], im["channels"]] == [3, 2, 1]   # cols, rows, channels
    assert im["values"] == [1.0, 2.0, 3.0, 4.0, 5.0, 6.0]
    assert d["kind"][1].get("colormap") is not None                # set (magma)

    h = by_index[heat.index]
    assert h["kind"][1].get("show_values", False) is True         # show_values
    assert h["kind"][1].get("value_decimals", 2) == 1             # decimals
    assert h["kind"][1].get("x_categories") == ["a", "b"]         # col names
    assert h["kind"][1].get("y_categories") == ["x", "y"]         # row names

    c = by_index[con.index]
    assert c["kind"][0] == "ContourState"
    cd = f["data"][con.index]["samples"][1]
    assert cd["x_coords"] == xs and cd["y_coords"] == ys          # node coordinates follow
    assert c["kind"][1].get("levels") == [0.5, 1.5]               # explicit levels
    assert [cd["cols"], cd["rows"]] == [3, 2]

    fl = by_index[filled.index]
    assert fl["kind"][1].get("node_aligned", False) is True       # node aligned
    # One value is a level count, which the series turns into that many levels.
    assert fl["kind"][1].get("levels") == [0.0, 1.0, 2.0, 3.0]

    im = f["data"][rgb.index]["samples"][1]
    assert [im["cols"], im["rows"], im["channels"]] == [2, 1, 4]
    assert im["values"] == [1.0, 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0]   # red, green as RGBA


def test_grid_series_reject_bad_shapes(session):
    ax = session.figure().subplot(1, 1, 1)
    with pytest.raises(ValueError):
        ax.imshow([1.0, 2.0])
    with pytest.raises(ValueError):
        ax.heatmap([[1, 2]], col_names=["only one"])
    with pytest.raises(ValueError):
        ax.contour([[1, 2, 3]])
    with pytest.raises(ValueError):
        ax.contour([[1, 2], [3, 4]], x=[0, 1])


@pytest.fixture
def easy(session, monkeypatch):
    """The easy API on ``session``, its figure's window taken as open already."""
    from spectra import _easy

    monkeypatch.setattr(_easy._state, "_session", session)
    fig = _easy.figure()
    _easy._state._pending_show.discard(id(fig))
    try:
        yield _easy
    finally:
        _easy._state.shutdown()


def _wait_for(check, timeout=5.0):
    deadline = time.monotonic() + timeout
    while not check():
        assert time.monotonic() < deadline, "timed out"
        time.sleep(0.02)


def test_sliders_update_their_series(easy, session, monkeypatch):
    """ifplot / ihline / ivline follow their sliders.  Their thread used to die
    on its first pass, and did not start when the window was open already."""
    fig = easy.gcf()
    curve = easy.ifplot(lambda x, a, b: a * x + b, 0, 1, n=2,
                        params=[("a", 1.0, -5, 5), ("b", 0.0, -5, 5)])
    easy.ihline(0.5, -1, 1)
    easy.ivline(0.25, -1, 1)
    # The backend has the sliders, at their first values.
    assert easy._poll_knob_values(session) == {
        (fig.id, "a"): 1.0, (fig.id, "b"): 0.0, (fig.id, "Y line"): 0.5, (fig.id, "X line"): 0.25}

    knobs = {(fig.id, "a"): 2.0, (fig.id, "b"): 3.0, (fig.id, "Y line"): -0.5,
             (fig.id, "X line"): 0.75}   # the user drags them
    monkeypatch.setattr(easy, "_poll_knob_values", lambda s: dict(knobs))

    def points(i):
        return _xy(_doc(session, fig.id)["data"][i])

    _wait_for(lambda: points(0) == [(0.0, 3.0), (1.0, 5.0)])
    _wait_for(lambda: [y for _, y in points(1)] == [-0.5, -0.5])
    _wait_for(lambda: [x for x, _ in points(2)] == [0.75, 0.75])

    # Sliders at rest send nothing.
    sent = []
    monkeypatch.setattr(type(curve), "set_data", lambda self, x, y: sent.append(self))
    time.sleep(0.3)
    assert sent == []
    knobs[fig.id, "a"] = 4.0
    _wait_for(lambda: sent)
    assert sent == [curve]


def test_every_interactive_line_has_a_slider_of_its_own(easy, session):
    # Another script, whose figure has a slider of the same name.
    local = session._socket_path == ""   # a local session is alone
    other = session if local else Session(socket=session._socket_path, auto_launch=False)
    theirs = other.figure("theirs")
    other._add_knob(theirs.id, "Y line", 1.0, 0.0, 10.0)
    fig = easy.gcf()
    easy.ihline(2.0, 0, 10)
    easy.ihline(700.0, 0, 1000)
    easy.ivline(0.25)
    easy.ihline(3.0, 0, 10, knob_name="level")
    with pytest.warns(UserWarning, match="'level' already .0 to 10, from 3."):
        easy.ihline(4.0, 0, 10, knob_name="level")
    assert easy._poll_knob_values(session) == {
        (theirs.id, "Y line"): 1.0, (fig.id, "Y line"): 2.0, (fig.id, "Y line 2"): 700.0,
        (fig.id, "X line"): 0.25, (fig.id, "level"): 3.0}

    def heights():
        data = _doc(session, fig.id)["data"]
        return [_xy(data[i])[0][1] for i in range(len(data))]

    _wait_for(lambda: heights()[4] == 3.0)   # one slider moves both
    assert heights()[:2] == [2.0, 700.0]
    theirs.close()
    assert (theirs.id, "Y line") not in easy._poll_knob_values(session)
    if not local:
        other.close()


def test_ipc_sleep_does_not_wait_for_a_message_another_thread_read(backend_session, monkeypatch):
    """select() may see the reply of another thread's request; by the time the
    lock is free it is gone, and recv() would hold the lock until it timed out."""
    import select

    from spectra import ipc_sleep

    real, calls = select.select, []

    def stale_first(r, w, x, timeout=None):
        calls.append(timeout)
        return (r, [], []) if len(calls) == 1 else real(r, w, x, timeout)

    monkeypatch.setattr(select, "select", stale_first)
    t0 = time.monotonic()
    ipc_sleep(backend_session, 0.1)
    assert time.monotonic() - t0 < 2.0
    assert backend_session._lock.acquire(blocking=False)
    backend_session._lock.release()


def test_line_axes_without_limits_fit_the_data(session):
    """ax.line() without set_xlim() / set_ylim() stays autoscaled, also with
    reference lines (their span is not data) and on a second y axis."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([10.0, 20.0, 30.0], [100.0, 400.0, 200.0])
    ax.hline(300.0)
    ax.vline(15.0)
    ax.twinx().line([10.0, 20.0], [5000.0, 6000.0])
    f = _doc(session, fig.id)
    for entry in f["axes"]:
        state = entry["axes"][1]
        assert "x_limits" not in state and "y_limits" not in state
    flags = [(s["series"].get("excluded_from_autoscale", False),
              s["series"].get("reference_line", False)) for s in f["series"]]
    assert sorted(flags) == [(False, False)] * 2 + [(True, True)] * 2


def test_reconnect_returns_the_sessions_figures(session):
    ids = [session.figure(title=name).id for name in ("one", "two")]
    assert sorted(session.reconnect()["figure_ids"]) == sorted(ids)


def test_reconnect_after_a_lost_connection(backend_session):
    """The backend still holds the figures when the connection is gone."""
    s = backend_session
    ids = [s.figure(title=name).id for name in ("one", "two")]
    s._transport.close()
    assert sorted(s.reconnect()["figure_ids"]) == sorted(ids)
    assert sorted(s.list_figures()) == sorted(ids)


# ─── What only the session in this process does ──────────────────────────────


@pytest.fixture
def local():
    if _embed_library() is None:
        pytest.skip("libspectra_embed not built")
    with Session(transport="local") as s:
        yield s


def test_a_local_session_says_what_it_cannot_do(local):
    from spectra._errors import BackendError

    fig = local.figure()
    with pytest.raises(BackendError, match="no windows|on Windows yet"):
        fig.show()
    with pytest.raises(BackendError, match="Spectra backend"):
        local._request(P.REQ_LIST_TOPICS)
    assert fig.id in local.list_figures()   # and goes on


@pytest.mark.parametrize(
    "ext, start",
    [("png", b"\x89PNG"), ("svg", b"<"), ("pdf", b"%PDF"), ("html", b"<!DOCTYPE html>")],
)
def test_a_local_session_saves_under_any_name(local, tmp_path, ext, start):
    """python.exe's code page has no Hebrew letters; file names are UTF-8 all the same."""
    fig = local.figure(width=320, height=200)
    fig.subplot(1, 1, 1).line([0.0, 1.0], [0.0, 1.0])
    folder = tmp_path / "\u05ea\u05d9\u05e7\u05d9\u05d9\u05d4"
    folder.mkdir()
    path = folder / f"\u05d2\u05e8\u05e3 \u00e9.{ext}"
    for _ in range(2):   # the second one replaces the first
        fig.savefig(str(path))
        assert path.read_bytes().startswith(start)
    assert [p.name for p in folder.iterdir()] == [path.name]


def test_an_export_leaves_ctrl_c_to_python(local, tmp_path):
    import signal

    # A shell starts its background jobs with SIGINT ignored.
    before = signal.signal(signal.SIGINT, signal.default_int_handler)
    try:
        fig = local.figure(width=320, height=200)
        fig.subplot(1, 1, 1).line([0.0, 1.0], [0.0, 1.0])
        fig.savefig(str(tmp_path / "a.png"))
        with pytest.raises(KeyboardInterrupt):
            signal.raise_signal(signal.SIGINT)
            time.sleep(1.0)
    finally:
        signal.signal(signal.SIGINT, before)


@pytest.mark.skipif(os.name == "nt", reason="Windows has no SIGTERM to handle")
def test_sigterm_ends_a_process_that_is_saving_a_figure(local, tmp_path):
    import signal
    import subprocess

    code = """
import sys, spectra as sp
s = sp.Session(transport="local")
fig = s.figure(width=320, height=200)
fig.subplot(1, 1, 1).line([0.0, 1.0], [0.0, 1.0])
for k in range(5):
    fig.savefig(sys.argv[1], width=4000, height=3000)   # most of the time in the export itself
    print(k, flush=True)
"""
    env = dict(os.environ, PYTHONPATH=os.pathsep.join(p for p in sys.path if p))
    child = subprocess.Popen(
        [sys.executable, "-c", code, str(tmp_path / "a.png")], stdout=subprocess.PIPE, env=env
    )
    with child:
        assert child.stdout.readline().strip() == b"0"
        time.sleep(0.4)
        child.terminate()
        child.stdout.read()
        assert child.wait(30) == -signal.SIGTERM


def test_the_easy_api_draws_in_a_local_session(monkeypatch, tmp_path):
    if _embed_library() is None:
        pytest.skip("libspectra_embed not built")
    import spectra as sp
    from spectra import _easy, _inline

    monkeypatch.setenv("SPECTRA_TRANSPORT", "local")
    monkeypatch.delenv("SPECTRA_DISPLAY", raising=False)
    _easy._state.shutdown()
    monkeypatch.setattr(_easy._state, "_warned_no_display", False)
    try:
        with pytest.warns(RuntimeWarning, match="has no windows"):
            sp.plot([0.0, 1.0, 2.0], [1.0, 3.0, 2.0])
        sp.savefig(str(tmp_path / "easy.png"))
        assert (tmp_path / "easy.png").read_bytes().startswith(b"\x89PNG")
        import spectra.pyplot as plt

        called = []
        for opens_a_window in (sp.show, plt.show, plt.draw, lambda: plt.pause(0.01),
                               lambda: sp.live(called.append)):
            with pytest.raises(RuntimeError, match="savefig"):
                opens_a_window()
        assert called == []
        # A file object and a notebook image go through a temporary file, which
        # Windows lets the library write only while Python has it closed.
        for fmt, start in (("png", b"\x89PNG"), ("pdf", b"%PDF")):
            out = io.BytesIO()
            sp.savefig(out, format=fmt)
            assert out.getvalue().startswith(start)
        assert _inline.render_png(_easy._state._current_fig).startswith(b"\x89PNG")
    finally:
        _easy._state.shutdown()


def test_local_sessions_have_their_own_figures(local):
    with Session(transport="local") as other:
        a, b = local.figure(), other.figure()
        assert local.list_figures() == [a.id]
        assert other.list_figures() == [b.id]


def test_a_closed_local_session_refuses_requests(local):
    from spectra._errors import ConnectionError as SpectraConnectionError

    fig = local.figure()
    local.close()
    with pytest.raises(SpectraConnectionError):
        fig.subplot(1, 1, 1)


def test_a_local_session_is_closed_while_it_is_used(local):
    """Another thread's request must not run on a client that is gone."""
    import threading

    from spectra._errors import SpectraError

    ax = local.figure().subplot(1, 1, 1)
    failed = []

    def draw():
        try:
            while True:
                ax.line([0.0, 1.0], [0.0, 1.0])
        except SpectraError as e:
            failed.append(e)

    threads = [threading.Thread(target=draw) for _ in range(4)]
    for t in threads:
        t.start()
    time.sleep(0.05)
    local.close()
    for t in threads:
        t.join(10)
    assert len(failed) == len(threads)


def test_ipc_sleep_in_a_local_session_sleeps(local):
    from spectra import ipc_sleep

    t0 = time.monotonic()
    ipc_sleep(local, 0.2)
    assert 0.15 < time.monotonic() - t0 < 2.0


def test_the_transport_can_be_chosen_by_the_environment(monkeypatch):
    if _embed_library() is None:
        pytest.skip("libspectra_embed not built")
    monkeypatch.setenv("SPECTRA_TRANSPORT", "local")
    with Session() as s:
        assert s._backend_mode == "local"


def test_transport_arguments_are_checked():
    with pytest.raises(ValueError, match="transport must be"):
        Session(transport="pipe")
    with pytest.raises(ValueError, match="no socket"):
        Session(socket="/tmp/x.sock", transport="local")


def test_both_transports_draw_the_same_picture(backend_session, local, tmp_path):
    files = []
    for name, s in (("backend", backend_session), ("local", local)):
        fig = s.figure(width=640, height=400)
        ax = fig.subplot(1, 1, 1)
        ax.line([0.0, 1.0, 2.0], [1.0, 3.0, 2.0], label="a")
        ax.scatter([0.5, 1.5], [2.0, 1.0], label="b")
        ax.set_title("the same")
        path = tmp_path / f"{name}.png"
        fig.savefig(str(path), theme="light")
        files.append(path.read_bytes())
    assert files[0] == files[1]


def test_a_figure_that_is_saved_does_not_stop_the_others(backend_session, tmp_path):
    """savefig() of one program stopped every live plot of the backend until
    the picture was drawn."""
    import threading

    fig = backend_session.figure()
    n = 20_000
    fig.subplot(1, 1, 1).line(list(range(n)), [math.sin(i) for i in range(n)])
    try:
        fig.savefig(str(tmp_path / "small.png"), width=100, height=100)
    except BackendError as exc:
        pytest.skip(f"no renderer: {exc}")
    other = Session(socket=backend_session._socket_path, auto_launch=False)
    try:
        line = other.figure().subplot(1, 1, 1).line([0.0], [0.0])
        spent = []

        def save():
            t = time.monotonic()
            fig.savefig(str(tmp_path / "big.png"), width=6000, height=6000)
            spent.append(time.monotonic() - t)

        saving = threading.Thread(target=save)
        saving.start()
        slowest, answers = 0.0, 0
        while saving.is_alive():
            t = time.monotonic()
            line.append([float(answers)], [0.0])
            slowest = max(slowest, time.monotonic() - t)
            answers += 1
            time.sleep(0.005)
        saving.join()
    finally:
        other.close()
    assert spent and (tmp_path / "big.png").stat().st_size > 0
    assert slowest < 0.5 * spent[0], (slowest, spent, answers)


def test_a_figure_is_saved_without_its_background(backend_session, tmp_path):
    fig = backend_session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [0.0, 1.0])
    size = {}
    for transparent in (False, True):
        path = tmp_path / f"{transparent}.svg"
        try:
            fig.savefig(path, transparent=transparent)
        except BackendError as exc:
            pytest.skip(f"no renderer: {exc}")
        size[transparent] = path.stat().st_size
    assert size[True] < size[False]
