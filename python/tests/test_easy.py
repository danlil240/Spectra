"""Tests for the easy API (_easy.py).

These tests verify the pure-Python logic without requiring a backend connection.
They test argument parsing, color parsing, data conversion, and API surface.
"""

import pytest
import sys
import os

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra._easy import (
    _to_list,
    _parse_color,
    _color_letter,
    _apply_color,
    _parse_xy_args,
    _EasyState,
)


# ─── Theme-aware colour letters ──────────────────────────────────────────────

class _FakeSeries:
    def __init__(self, with_letter=True):
        self.calls = []
        if with_letter:
            self.set_color_letter = lambda letter: self.calls.append(("letter", letter))

    def set_color(self, r, g, b, a=1.0):
        self.calls.append(("rgb", (r, g, b, a)))


class TestColorLetters:
    def test_letters_and_names_map_to_letters(self):
        for name, letter in [("k", "k"), ("black", "k"), ("b", "b"), ("Blue", "b"),
                             ("w", "w"), ("white", "w"), ("y", "y"), (" red ", "r")]:
            assert _color_letter(name) == letter

    def test_other_colours_have_no_letter(self):
        assert _color_letter("orange") is None
        assert _color_letter("#FF0000") is None
        assert _color_letter((1.0, 0.0, 0.0)) is None
        assert _color_letter(None) is None

    def test_named_letter_is_sent_as_letter_not_rgb(self):
        s = _FakeSeries()
        _apply_color(s, "k")
        assert s.calls == [("letter", "k")]

    def test_rgb_colours_still_sent_as_rgb(self):
        s = _FakeSeries()
        _apply_color(s, "#00FF00")
        assert s.calls == [("rgb", (0.0, 1.0, 0.0, 1.0))]

    def test_series_without_letter_support_falls_back_to_rgb(self):
        s = _FakeSeries(with_letter=False)
        _apply_color(s, "k")
        assert s.calls == [("rgb", (0.0, 0.0, 0.0, 1.0))]

    def test_none_leaves_series_alone(self):
        s = _FakeSeries()
        _apply_color(s, None)
        assert s.calls == []


# ─── _to_list ────────────────────────────────────────────────────────────────

class TestToList:
    def test_list_of_ints(self):
        assert _to_list([1, 2, 3]) == [1.0, 2.0, 3.0]

    def test_list_of_floats(self):
        assert _to_list([1.5, 2.5]) == [1.5, 2.5]

    def test_tuple(self):
        assert _to_list((10, 20, 30)) == [10.0, 20.0, 30.0]

    def test_generator(self):
        result = _to_list(x * 2 for x in range(3))
        assert result == [0.0, 2.0, 4.0]

    def test_range(self):
        assert _to_list(range(4)) == [0.0, 1.0, 2.0, 3.0]

    def test_empty(self):
        assert _to_list([]) == []

    def test_single(self):
        assert _to_list([42]) == [42.0]

    def test_numpy_array(self):
        try:
            import numpy as np
            arr = np.array([1.0, 2.0, 3.0])
            result = _to_list(arr)
            assert result == [1.0, 2.0, 3.0]
        except ImportError:
            pytest.skip("numpy not installed")

    def test_numpy_2d(self):
        try:
            import numpy as np
            arr = np.array([[1, 2], [3, 4]])
            result = _to_list(arr)
            assert result == [1.0, 2.0, 3.0, 4.0]
        except ImportError:
            pytest.skip("numpy not installed")


# ─── _parse_color ─────────────────────────────────────────────────────────────

class TestParseColor:
    def test_none(self):
        assert _parse_color(None) is None

    def test_named_red(self):
        r, g, b, a = _parse_color("red")
        assert r == 1.0
        assert a == 1.0

    def test_named_shorthand(self):
        assert _parse_color("r") is not None
        assert _parse_color("g") is not None
        assert _parse_color("b") is not None
        assert _parse_color("c") is not None
        assert _parse_color("m") is not None
        assert _parse_color("y") is not None
        assert _parse_color("k") is not None
        assert _parse_color("w") is not None

    def test_named_extended(self):
        assert _parse_color("orange") is not None
        assert _parse_color("purple") is not None
        assert _parse_color("pink") is not None
        assert _parse_color("gray") is not None
        assert _parse_color("grey") is not None

    def test_case_insensitive(self):
        assert _parse_color("RED") == _parse_color("red")
        assert _parse_color("Blue") == _parse_color("blue")

    def test_hex_6(self):
        r, g, b, a = _parse_color("#FF0000")
        assert r == 1.0
        assert g == 0.0
        assert b == 0.0
        assert a == 1.0

    def test_hex_8(self):
        r, g, b, a = _parse_color("#FF000080")
        assert r == 1.0
        assert g == 0.0
        assert b == 0.0
        assert abs(a - 128 / 255.0) < 0.01

    def test_tuple_rgb(self):
        assert _parse_color((0.5, 0.6, 0.7)) == (0.5, 0.6, 0.7, 1.0)

    def test_tuple_rgba(self):
        assert _parse_color((0.1, 0.2, 0.3, 0.4)) == (0.1, 0.2, 0.3, 0.4)

    def test_list_rgb(self):
        assert _parse_color([1.0, 0.0, 0.0]) == (1.0, 0.0, 0.0, 1.0)

    def test_unknown_name(self):
        with pytest.raises(ValueError):
            _parse_color("notacolor")

    def test_empty_string(self):
        with pytest.raises(ValueError):
            _parse_color("")

    def test_bad_hex(self):
        with pytest.raises(ValueError):
            _parse_color("#ZZ")


# ─── _parse_xy_args ──────────────────────────────────────────────────────────

class TestParseXYArgs:
    def test_empty(self):
        x, y = _parse_xy_args(())
        assert x == []
        assert y == []

    def test_y_only(self):
        x, y = _parse_xy_args(([10, 20, 30],))
        assert x == [0.0, 1.0, 2.0]
        assert y == [10.0, 20.0, 30.0]

    def test_x_and_y(self):
        x, y = _parse_xy_args(([1, 2, 3], [4, 5, 6]))
        assert x == [1.0, 2.0, 3.0]
        assert y == [4.0, 5.0, 6.0]

    def test_single_value_y(self):
        x, y = _parse_xy_args(([42],))
        assert x == [0.0]
        assert y == [42.0]

    def test_numpy_y_only(self):
        try:
            import numpy as np
            x, y = _parse_xy_args((np.array([1.0, 2.0, 3.0]),))
            assert x == [0.0, 1.0, 2.0]
            assert y == [1.0, 2.0, 3.0]
        except ImportError:
            pytest.skip("numpy not installed")


# ─── _EasyState ──────────────────────────────────────────────────────────────

class TestEasyState:
    def test_initial_state(self):
        state = _EasyState()
        assert state._session is None
        assert state._current_fig is None
        assert state._current_axes is None
        assert state._figures == []
        assert state._live_threads == []
        assert state._shutting_down is False

    def test_shutdown_without_session(self):
        state = _EasyState()
        state.shutdown()  # should not raise
        assert state._shutting_down is False  # reset so new plots can be created
        assert state._session is None

    def test_double_shutdown(self):
        state = _EasyState()
        state.shutdown()
        state.shutdown()  # should not raise


# ─── API Surface ─────────────────────────────────────────────────────────────

class TestAPISurface:
    """Verify all expected functions are importable."""

    def test_plot_functions(self):
        from spectra import plot, scatter, stem, hist, bar, hline, vline, fplot
        assert callable(plot)
        assert callable(scatter)
        assert callable(stem)
        assert callable(hist)
        assert callable(bar)
        assert callable(hline)
        assert callable(vline)
        assert callable(fplot)

    def test_3d_functions(self):
        from spectra import plot3, scatter3, surf
        assert callable(plot3)
        assert callable(scatter3)
        assert callable(surf)

    def test_axes_config(self):
        from spectra import title, xlabel, ylabel, xlim, ylim, grid, legend
        assert callable(title)
        assert callable(xlabel)
        assert callable(ylabel)
        assert callable(xlim)
        assert callable(ylim)
        assert callable(grid)
        assert callable(legend)

    def test_figure_management(self):
        from spectra import figure, subplot, gcf, gca, subplots
        assert callable(figure)
        assert callable(subplot)
        assert callable(gcf)
        assert callable(gca)
        assert callable(subplots)

    def test_live_functions(self):
        from spectra import live, stop_live, append
        assert callable(live)
        assert callable(stop_live)
        assert callable(append)

    def test_lifecycle(self):
        from spectra import show, close, close_all, clear
        assert callable(show)
        assert callable(close)
        assert callable(close_all)
        assert callable(clear)

    def test_plotn(self):
        from spectra import plotn
        assert callable(plotn)

    def test_line_alias(self):
        from spectra import line, plot
        assert line is plot

    def test_all_in_all(self):
        import spectra
        expected = [
            "plot", "scatter", "stem", "hist", "bar", "hline", "vline", "fplot",
            "plot3", "scatter3", "surf", "plotn", "subplots",
            "figure", "subplot", "gcf", "gca",
            "title", "xlabel", "ylabel", "xlim", "ylim", "grid", "legend",
            "live", "stop_live", "record", "append", "show", "close", "close_all", "clear",
            "line",
            "Session", "Figure", "Axes", "Series",
            "SpectraError", "ConnectionError", "ProtocolError",
            "TimeoutError", "FigureNotFoundError", "BackendError",
            "ipc_sleep", "FramePacer", "BackendAnimator",
        ]
        for name in expected:
            assert name in spectra.__all__, f"{name} not in __all__"


# ─── Backward Compatibility ──────────────────────────────────────────────────

class TestBackwardCompat:
    """Ensure old API patterns still work."""

    def test_default_session_attr(self):
        import spectra as sp
        assert hasattr(sp, "_default_session")

    def test_current_figure_attr(self):
        import spectra as sp
        assert hasattr(sp, "_current_figure")

    def test_current_axes_attr(self):
        import spectra as sp
        assert hasattr(sp, "_current_axes")

    def test_line_is_plot(self):
        import spectra as sp
        assert sp.line is sp.plot

    def test_close_without_session(self):
        """close() should not raise even if no session exists."""
        from spectra._easy import _state
        old_fig = _state._current_fig
        _state._current_fig = None
        try:
            from spectra import close
            close()  # should not raise
        finally:
            _state._current_fig = old_fig

    def test_close_all_without_session(self):
        """close_all() should not raise even if no session exists."""
        from spectra._easy import _state, close_all
        old_session = _state._session
        _state._session = None
        try:
            close_all()  # should not raise
        finally:
            _state._session = old_session
            _state._shutting_down = False

    def test_show_without_session(self):
        """show() should not raise even if no session exists."""
        from spectra._easy import _state
        old_session = _state._session
        _state._session = None
        try:
            from spectra import show
            show()  # should not raise
        finally:
            _state._session = old_session


# ─── Edge Cases ──────────────────────────────────────────────────────────────

class TestEdgeCases:
    def test_parse_xy_large(self):
        data = list(range(10000))
        x, y = _parse_xy_args((data,))
        assert len(x) == 10000
        assert len(y) == 10000

    def test_parse_color_whitespace(self):
        assert _parse_color("  red  ") is not None

    def test_parse_color_hex_lowercase(self):
        r, g, b, a = _parse_color("#ff0000")
        assert r == 1.0

    def test_to_list_mixed_types(self):
        result = _to_list([1, 2.5, True, 0])
        assert result == [1.0, 2.5, 1.0, 0.0]
