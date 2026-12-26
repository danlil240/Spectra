"""Tests for the EmbedSurface Python ctypes wrapper."""

import pytest
import ctypes

# Probe for libspectra_embed.so at import time WITHOUT raising a module-level
# skip (which would break launch_testing's pytest_pycollect_makemodule hook).
# Use a flag + @pytest.mark.skipif on each test class instead.
try:
    from spectra._embed import (
        _load_lib,
        EmbedSurface,
        EmbedFigure,
        EmbedAxes,
        EmbedSeries,
        MOUSE_LEFT,
        MOUSE_RIGHT,
        ACTION_PRESS,
        ACTION_RELEASE,
        MOD_SHIFT,
        MOD_CONTROL,
        KEY_R,
        KEY_ESCAPE,
    )
    _load_lib()  # probe load (not just path lookup) so missing deps skip cleanly
    _EMBED_AVAILABLE = True
    _EMBED_ERROR = None
except (ImportError, FileNotFoundError, OSError) as _exc:
    _EMBED_AVAILABLE = False
    _EMBED_ERROR = _exc

def _embed_skip_reason(err):
    if isinstance(err, FileNotFoundError):
        return (
            "libspectra_embed (C FFI shared library) is not built: configure with "
            "-DSPECTRA_BUILD_EMBED_SHARED=ON and build target spectra_embed, "
            "or set SPECTRA_EMBED_LIB=/path/to/libspectra_embed.so"
        )
    first = str(err).strip().splitlines()[0] if str(err).strip() else type(err).__name__
    return f"libspectra_embed found but could not be loaded: {first}"


_skip_embed = pytest.mark.skipif(
    not _EMBED_AVAILABLE,
    reason=_embed_skip_reason(_EMBED_ERROR) if _EMBED_ERROR else "",
)


# ─── Construction ────────────────────────────────────────────────────────────


@_skip_embed
class TestConstruction:
    def test_default(self):
        s = EmbedSurface(800, 600)
        assert s.is_valid
        assert s.width == 800
        assert s.height == 600

    def test_small(self):
        s = EmbedSurface(64, 64)
        assert s.is_valid
        assert s.width == 64
        assert s.height == 64

    def test_cleanup(self):
        """Surface cleans up without crash on __del__."""
        s = EmbedSurface(64, 64)
        assert s.is_valid
        del s  # should not raise


# ─── Figure Management ───────────────────────────────────────────────────────


@_skip_embed
class TestFigure:
    def test_create_figure(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        assert isinstance(fig, EmbedFigure)

    def test_another_figure_can_be_shown(self):
        s = EmbedSurface(200, 150)
        first, second = s.figure(), s.figure()
        first.subplot(1, 1, 1).line([0, 1], [0, 1])
        second.subplot(1, 1, 1).line([0, 1], [1, 0])
        picture = s.render()
        s.set_active_figure(second)
        assert s.render() != picture
        s.set_active_figure(first)
        assert s.render() == picture
        with pytest.raises(ValueError, match="another surface"):
            s.set_active_figure(EmbedSurface(64, 64).figure())

    def test_a_refused_surface_says_why(self):
        with pytest.raises(RuntimeError, match="at least 1"):
            EmbedSurface(0, 100)

    def test_subplot(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        assert isinstance(ax, EmbedAxes)

    def test_subplot3d(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot3d(1, 1, 1)
        assert isinstance(ax, EmbedAxes)


# ─── Series ──────────────────────────────────────────────────────────────────


@_skip_embed
class TestSeries:
    def test_line(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.line([0, 1, 2], [0, 1, 4])
        assert isinstance(series, EmbedSeries)

    def test_line_with_label(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.line([0, 1, 2], [0, 1, 4], label="my data")
        assert isinstance(series, EmbedSeries)

    def test_scatter(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.scatter([0, 1, 2], [0, 1, 4])
        assert isinstance(series, EmbedSeries)

    def test_set_data(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.line([0, 1, 2], [0, 1, 4])
        series.set_x([10, 20, 30])
        series.set_y([100, 200, 300])

    def test_unix_times_keep_their_seconds(self):
        t0 = 1766480523.0
        ax = EmbedSurface(128, 128).figure().subplot(1, 1, 1)
        series = ax.line([t0, t0 + 1, t0 + 2], [0, 1, 4])
        assert ax.get_xlim() == pytest.approx((t0, t0 + 2), abs=0.5, rel=0)
        series.append_xy(t0 + 3, 1)
        series.append_data([t0 + 4, t0 + 5], [1, 2])
        assert ax.get_xlim() == pytest.approx((t0, t0 + 5), abs=0.5, rel=0)
        series.set_data([t0 + 10, t0 + 11], [1, 2])
        assert ax.get_xlim() == pytest.approx((t0 + 10, t0 + 11), abs=0.5, rel=0)
        ax.set_xlim(t0 + 0.25, t0 + 0.75)
        assert ax.get_xlim() == (t0 + 0.25, t0 + 0.75)

    def test_numpy_data(self):
        """Verify numpy arrays work if numpy is available."""
        try:
            import numpy as np
        except ImportError:
            pytest.skip("numpy not installed")

        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        x = np.linspace(0, 10, 100)
        y = np.sin(x)
        series = ax.line(x, y, label="np.sin")
        assert isinstance(series, EmbedSeries)

    @pytest.mark.parametrize("call", [
        lambda ax, line, line3d, v: line.set_x(v),
        lambda ax, line, line3d, v: line.set_y(v),
        lambda ax, line, line3d, v: line.set_data(v, v),
        lambda ax, line, line3d, v: line.append_data(v, v),
        lambda ax, line, line3d, v: ax.line(v, v),
        lambda ax, line, line3d, v: ax.scatter(v, v),
        lambda ax, line, line3d, v: line3d.set_z(v),
    ], ids=["set_x", "set_y", "set_data", "append_data", "line", "scatter", "set_z"])
    def test_arrays_go_to_the_library_without_a_copy(self, call):
        """A copy of a long array costs more than drawing it.  0.8.1 and 0.9.0 made
        float64 arrays of float32 ones, and live plots became up to four times slower."""
        import tracemalloc

        np = pytest.importorskip("numpy")
        fig = EmbedSurface(128, 128).figure()
        ax = fig.subplot(1, 2, 1)
        line = ax.line([0, 1], [0, 1])
        line3d = fig.subplot3d(1, 2, 2).line3d([0, 1], [0, 1], [0, 1])
        for dtype in (np.float32, np.float64):
            values = np.arange(100_000, dtype=dtype)
            tracemalloc.start()
            try:
                call(ax, line, line3d, values)
                peak = tracemalloc.get_traced_memory()[1]
            finally:
                tracemalloc.stop()
            assert peak < values.nbytes / 4, dtype.__name__

    def test_float32_and_float64_arrays_draw_the_same(self):
        np = pytest.importorskip("numpy")
        t0 = 1766480000.0   # a float32 is exact in steps of 128 s here
        x64 = t0 + 128.0 * np.arange(500)
        y64 = np.sin(np.arange(500) / 20).astype(np.float32).astype(np.float64)
        limits, pictures = [], []
        for x, y in ((x64, y64), (x64.astype(np.float32), y64.astype(np.float32)),
                     (x64, y64.astype(np.float32))):
            surface = EmbedSurface(200, 150)
            ax = surface.figure().subplot(1, 1, 1)
            line = ax.line([0, 1], [0, 1])
            line.set_data(x, y)
            limits.append(ax.get_xlim() + ax.get_ylim())
            pictures.append(surface.render())
        assert limits[1] == pytest.approx(limits[0], abs=1e-6, rel=0)
        assert limits[2] == pytest.approx(limits[0], abs=1e-6, rel=0)
        assert pictures[0] == pictures[1] == pictures[2]

    def test_length_mismatch(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        with pytest.raises(AssertionError):
            ax.line([0, 1, 2], [0, 1])


# ─── Rendering ───────────────────────────────────────────────────────────────


@_skip_embed
class TestRendering:
    def test_render_returns_bytes(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        fig.subplot(1, 1, 1)
        pixels = s.render()
        assert isinstance(pixels, bytes)
        assert len(pixels) == 64 * 64 * 4

    def test_render_with_data(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0, 1, 2, 3], [0, 1, 4, 9])
        pixels = s.render()
        nonzero = sum(1 for b in pixels if b != 0)
        assert nonzero > 100

    def test_render_into(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        fig.subplot(1, 1, 1)
        buf = (ctypes.c_uint8 * (64 * 64 * 4))()
        ok = s.render_into(buf)
        assert ok

    def test_multiple_renders(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        fig.subplot(1, 1, 1)
        for _ in range(5):
            pixels = s.render()
            assert len(pixels) == 64 * 64 * 4


# ─── Resize ──────────────────────────────────────────────────────────────────


@_skip_embed
class TestResize:
    def test_resize(self):
        s = EmbedSurface(100, 100)
        fig = s.figure()
        fig.subplot(1, 1, 1)
        ok = s.resize(200, 150)
        assert ok
        assert s.width == 200
        assert s.height == 150

    def test_render_after_resize(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0, 1, 2], [0, 1, 4])
        s.render()
        s.resize(128, 96)
        pixels = s.render()
        assert len(pixels) == 128 * 96 * 4


# ─── Input Forwarding ───────────────────────────────────────────────────────


@_skip_embed
class TestInput:
    def test_mouse_move(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)
        s.mouse_move(64.0, 64.0)  # should not crash

    def test_mouse_button(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)
        s.mouse_button(MOUSE_LEFT, ACTION_PRESS, 0, 64.0, 64.0)
        s.mouse_button(MOUSE_LEFT, ACTION_RELEASE, 0, 64.0, 64.0)

    def test_scroll(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)
        s.scroll(0.0, 1.0, 64.0, 64.0)
        s.scroll(0.0, -1.0, 64.0, 64.0)

    def test_key(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)
        s.key(KEY_R, ACTION_PRESS, 0)
        s.key(KEY_R, ACTION_RELEASE, 0)

    def test_update(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)
        s.update(0.016)
        s.update(0.016)

    def test_pan_workflow(self):
        """Simulate a full pan interaction."""
        s = EmbedSurface(200, 200)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0, 1, 2, 3], [0, 1, 4, 9])
        s.render()

        # Press, drag, release
        s.mouse_button(MOUSE_LEFT, ACTION_PRESS, 0, 100.0, 100.0)
        s.mouse_move(120.0, 110.0)
        s.mouse_move(140.0, 120.0)
        s.mouse_button(MOUSE_LEFT, ACTION_RELEASE, 0, 140.0, 120.0)
        s.render()  # should render with panned view

    def test_zoom_workflow(self):
        """Simulate scroll-to-zoom."""
        s = EmbedSurface(200, 200)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0, 1, 2, 3, 4, 5], [0, 1, 4, 9, 16, 25])
        s.render()

        # Zoom in
        for _ in range(3):
            s.scroll(0.0, 1.0, 100.0, 100.0)
        s.render()

        # Zoom out
        for _ in range(3):
            s.scroll(0.0, -1.0, 100.0, 100.0)
        s.render()


# ─── Extended Construction ───────────────────────────────────────────────────


@_skip_embed
class TestExtendedConstruction:
    def test_with_theme(self):
        s = EmbedSurface(64, 64, theme="dark")
        assert s.is_valid

    def test_with_theme_light(self):
        s = EmbedSurface(64, 64, theme="light")
        assert s.is_valid

    def test_with_dpi_scale(self):
        s = EmbedSurface(64, 64, dpi_scale=2.0)
        assert s.is_valid

    def test_with_background_alpha(self):
        s = EmbedSurface(64, 64, background_alpha=0.5)
        assert s.is_valid

    def test_background_alpha_property_get_set(self):
        s = EmbedSurface(64, 64)
        s.background_alpha = 0.25
        assert abs(s.background_alpha - 0.25) < 1e-5

    def test_background_alpha_init_preserved(self):
        s = EmbedSurface(64, 64, background_alpha=0.75)
        assert abs(s.background_alpha - 0.75) < 1e-5


# ─── New Series Types ────────────────────────────────────────────────────────


@_skip_embed
class TestNewSeriesTypes:
    def test_histogram(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.histogram([1, 2, 2, 3, 3, 3, 4, 4, 5], bins=5)
        assert isinstance(series, EmbedSeries)

    def test_histogram_with_label(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.histogram([1, 2, 3, 4, 5], bins=3, label="dist")
        assert isinstance(series, EmbedSeries)

    def test_bar(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.bar([1, 2, 3, 4], [10, 20, 15, 25])
        assert isinstance(series, EmbedSeries)

    def test_bar_with_label(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        series = ax.bar([1, 2, 3], [5, 10, 7], label="values")
        assert isinstance(series, EmbedSeries)

    def test_bar_length_mismatch(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        with pytest.raises(AssertionError):
            ax.bar([1, 2, 3], [10, 20])

    def test_auto_fit(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0, 1, 2], [0, 1, 4])
        ax.auto_fit()  # must not crash

    def test_render_after_histogram(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.histogram(list(range(20)), bins=5)
        pixels = s.render()
        assert len(pixels) == 64 * 64 * 4

    def test_render_after_bar(self):
        s = EmbedSurface(64, 64)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.bar([1, 2, 3], [10, 20, 15])
        pixels = s.render()
        assert len(pixels) == 64 * 64 * 4


# ─── Callback APIs ─────────────────────────────────────────────────────────────


@_skip_embed
class TestCallbacks:
    def test_set_on_frame_and_clear(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)

        calls = []

        def on_frame(surface, time_sec, dt_sec):
            calls.append((surface, time_sec, dt_sec))

        s.set_on_frame(on_frame)
        s.update(0.016)
        assert len(calls) >= 1
        assert calls[0][0] is s

        s.clear_on_frame()
        prev = len(calls)
        s.update(0.016)
        assert len(calls) == prev

    def test_set_redraw_callback_accepts_none(self):
        s = EmbedSurface(128, 128)
        s.figure().subplot(1, 1, 1)

        s.set_redraw_callback(lambda: None)
        s.set_redraw_callback(None)  # must not raise

    def test_interactive_callback_setters_accept_none(self):
        s = EmbedSurface(128, 128)
        fig = s.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0, 1, 2], [0, 1, 4])
        s.render()

        s.set_on_point_selected(lambda ai, si, pi, x, y: None)
        s.set_on_series_selected(lambda ai, si: None)
        s.set_on_hover(lambda ai, si, pi, x, y: None)
        s.set_on_view_changed(lambda xmin, xmax, ymin, ymax: None)

        # Clear paths route through typed null callbacks and previously regressed.
        s.set_on_point_selected(None)
        s.set_on_series_selected(None)
        s.set_on_hover(None)
        s.set_on_view_changed(None)


_AFTER_CLOSE = """
from spectra._embed import EmbedSurface

with EmbedSurface(64, 64) as surface:
    fig = surface.figure()
    ax = fig.subplot(1, 1, 1)
    line = ax.line([0, 1], [0, 1])
for use in (lambda: line.set_y([1, 2]), lambda: line.set(width=2), line.properties,
            lambda: ax.set_title("x"), lambda: ax.line([0, 1], [0, 1]), lambda: ax.set(title="x"),
            lambda: fig.subplot(1, 1, 1), lambda: fig.set_title("x"), surface.render):
    try:
        use()
    except RuntimeError as e:
        assert str(e) == "the surface is closed"
    else:
        raise AssertionError("no error")
print("alive")
"""


@_skip_embed
def test_using_a_plot_after_its_surface_was_closed_raises():
    import os
    import subprocess
    import sys

    # In a process of its own: it would crash.
    env = {**os.environ, "PYTHONPATH": os.path.join(os.path.dirname(__file__), "..")}
    r = subprocess.run([sys.executable, "-c", _AFTER_CLOSE], env=env, capture_output=True, text=True)
    assert r.stdout.strip() == "alive", (r.returncode, r.stderr)
