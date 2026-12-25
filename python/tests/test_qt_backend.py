"""Tests for spectra.backends — Qt compatibility layer and backend_qtagg.

These tests verify the module structure, import mechanics, and non-GUI logic.
Everything that needs a Qt binding (PyQt6 / PySide6 / PyQt5 / PySide2) is
skipped when none is installed; ``pip install PyQt6`` to run them.
"""

from __future__ import annotations

import pytest

try:
    import spectra.backends._qt_compat  # noqa: F401

    _QT_IMPORT_ERROR = None
except ImportError as _exc:  # no Qt binding installed
    _QT_IMPORT_ERROR = _exc

requires_qt = pytest.mark.skipif(
    _QT_IMPORT_ERROR is not None,
    reason="no Qt binding installed (pip install PyQt6 | PySide6 | PyQt5 | PySide2)",
)


@pytest.mark.skipif(_QT_IMPORT_ERROR is None, reason="a Qt binding is installed")
def test_missing_qt_binding_gives_actionable_error():
    """Without any binding, importing the Qt backend explains how to fix it."""
    with pytest.raises(ImportError, match="pip install PyQt6"):
        import spectra.backends.backend_qtagg  # noqa: F401


# ─── Qt compat layer tests ───────────────────────────────────────────────────

@requires_qt
class TestQtCompat:
    """Tests for spectra.backends._qt_compat auto-detection."""

    def test_qt_api_is_string(self):
        from spectra.backends._qt_compat import QT_API
        assert isinstance(QT_API, str)
        assert QT_API in ("pyqt5", "pyside2", "pyqt6", "pyside6")

    def test_qt_version_is_5_or_6(self):
        from spectra.backends._qt_compat import QT_VERSION
        assert QT_VERSION in (5, 6)

    def test_qt_api_matches_version(self):
        from spectra.backends._qt_compat import QT_API, QT_VERSION
        if QT_API in ("pyqt5", "pyside2"):
            assert QT_VERSION == 5
        else:
            assert QT_VERSION == 6

    def test_core_imports_available(self):
        from spectra.backends._qt_compat import Qt, QTimer, QSize, QPointF
        assert Qt is not None
        assert QTimer is not None
        assert QSize is not None
        assert QPointF is not None

    def test_gui_imports_available(self):
        from spectra.backends._qt_compat import QImage, QPainter, QIcon, QColor
        assert QImage is not None
        assert QPainter is not None
        assert QIcon is not None
        assert QColor is not None

    def test_widget_imports_available(self):
        from spectra.backends._qt_compat import (
            QWidget, QVBoxLayout, QLabel, QToolBar, QFileDialog,
        )
        assert QWidget is not None
        assert QVBoxLayout is not None
        assert QLabel is not None
        assert QToolBar is not None
        assert QFileDialog is not None

    def test_signal_slot_available(self):
        from spectra.backends._qt_compat import Signal, Slot
        assert Signal is not None
        assert Slot is not None

    def test_action_import(self):
        """QAction is in QtWidgets (Qt5) vs QtGui (Qt6) — compat handles it."""
        from spectra.backends._qt_compat import QAction
        assert QAction is not None

    def test_mouse_event_pos_callable(self):
        from spectra.backends._qt_compat import mouse_event_pos
        assert callable(mouse_event_pos)

    def test_wheel_event_pos_callable(self):
        from spectra.backends._qt_compat import wheel_event_pos
        assert callable(wheel_event_pos)

    def test_exec_app_callable(self):
        from spectra.backends._qt_compat import exec_app
        assert callable(exec_app)

    def test_enum_value_callable(self):
        from spectra.backends._qt_compat import enum_value
        assert callable(enum_value)


# ─── Backend module structure tests ──────────────────────────────────────────

@requires_qt
class TestBackendStructure:
    """Tests for spectra.backends.backend_qtagg module structure."""

    def test_module_imports(self):
        import spectra.backends.backend_qtagg as mod
        assert hasattr(mod, "FigureCanvasSpectra")
        assert hasattr(mod, "NavigationToolbarSpectra")
        assert hasattr(mod, "SpectraWidget")

    def test_aliases_exist(self):
        from spectra.backends.backend_qtagg import FigureCanvas, NavigationToolbar
        from spectra.backends.backend_qtagg import FigureCanvasSpectra, NavigationToolbarSpectra
        assert FigureCanvas is FigureCanvasSpectra
        assert NavigationToolbar is NavigationToolbarSpectra

    def test_canvas_is_qwidget(self):
        from spectra.backends.backend_qtagg import FigureCanvasSpectra
        from spectra.backends._qt_compat import QWidget
        assert issubclass(FigureCanvasSpectra, QWidget)

    def test_toolbar_is_qtoolbar(self):
        from spectra.backends.backend_qtagg import NavigationToolbarSpectra
        from spectra.backends._qt_compat import QToolBar
        assert issubclass(NavigationToolbarSpectra, QToolBar)

    def test_widget_is_qwidget(self):
        from spectra.backends.backend_qtagg import SpectraWidget
        from spectra.backends._qt_compat import QWidget
        assert issubclass(SpectraWidget, QWidget)


# ─── Key/button/modifier mapping tests ──────────────────────────────────────

@requires_qt
class TestKeyMapping:
    """Tests for Qt → Spectra key/button/modifier translation."""

    def test_qt_button_left(self):
        from spectra.backends.backend_qtagg import _qt_button
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOUSE_LEFT
        assert _qt_button(Qt.LeftButton) == MOUSE_LEFT

    def test_qt_button_right(self):
        from spectra.backends.backend_qtagg import _qt_button
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOUSE_RIGHT
        assert _qt_button(Qt.RightButton) == MOUSE_RIGHT

    def test_qt_button_middle(self):
        from spectra.backends.backend_qtagg import _qt_button
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOUSE_MIDDLE
        assert _qt_button(Qt.MiddleButton) == MOUSE_MIDDLE

    def test_qt_button_unknown(self):
        from spectra.backends.backend_qtagg import _qt_button
        assert _qt_button(0) == 0

    def test_qt_mods_shift(self):
        from spectra.backends.backend_qtagg import _qt_mods
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOD_SHIFT
        assert _qt_mods(Qt.ShiftModifier) == MOD_SHIFT

    def test_qt_mods_control(self):
        from spectra.backends.backend_qtagg import _qt_mods
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOD_CONTROL
        assert _qt_mods(Qt.ControlModifier) == MOD_CONTROL

    def test_qt_mods_alt(self):
        from spectra.backends.backend_qtagg import _qt_mods
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOD_ALT
        assert _qt_mods(Qt.AltModifier) == MOD_ALT

    def test_qt_mods_combined(self):
        from spectra.backends.backend_qtagg import _qt_mods
        from spectra.backends._qt_compat import Qt
        from spectra._embed import MOD_SHIFT, MOD_CONTROL
        assert _qt_mods(Qt.ShiftModifier | Qt.ControlModifier) == (MOD_SHIFT | MOD_CONTROL)

    def test_qt_key_letters(self):
        from spectra.backends.backend_qtagg import _qt_key
        from spectra.backends._qt_compat import Qt
        assert _qt_key(Qt.Key_A) == Qt.Key_A  # A-Z match between Qt and GLFW
        assert _qt_key(Qt.Key_Z) == Qt.Key_Z

    def test_qt_key_numbers(self):
        from spectra.backends.backend_qtagg import _qt_key
        from spectra.backends._qt_compat import Qt
        assert _qt_key(Qt.Key_0) == Qt.Key_0
        assert _qt_key(Qt.Key_9) == Qt.Key_9

    def test_qt_key_escape(self):
        from spectra.backends.backend_qtagg import _qt_key
        from spectra.backends._qt_compat import Qt
        from spectra._embed import KEY_ESCAPE
        assert _qt_key(Qt.Key_Escape) == KEY_ESCAPE

    def test_qt_key_unknown(self):
        from spectra.backends.backend_qtagg import _qt_key
        assert _qt_key(0xFFFF) == 0


# ─── Icon generation tests ──────────────────────────────────────────────────

@requires_qt
class TestIcons:
    """Tests for toolbar icon generation."""

    def test_make_icon_returns_qicon(self):
        from spectra.backends.backend_qtagg import _make_icon
        from spectra.backends._qt_compat import QIcon
        icon = _make_icon("home")
        assert isinstance(icon, QIcon)

    def test_make_icon_unknown_name(self):
        from spectra.backends.backend_qtagg import _make_icon
        from spectra.backends._qt_compat import QIcon
        icon = _make_icon("nonexistent_icon")
        assert isinstance(icon, QIcon)

    def test_all_icons_available(self):
        from spectra.backends.backend_qtagg import _ICON_SVG
        expected = {"home", "back", "forward", "pan", "zoom", "save", "grid"}
        assert expected == set(_ICON_SVG.keys())


# ─── Backends package tests ─────────────────────────────────────────────────

class TestBackendsPackage:
    """Tests for the backends package itself."""

    def test_package_importable(self):
        import spectra.backends
        assert spectra.backends is not None

    @requires_qt
    def test_backend_qtagg_importable(self):
        import spectra.backends.backend_qtagg
        assert spectra.backends.backend_qtagg is not None

    @requires_qt
    def test_qt_compat_importable(self):
        import spectra.backends._qt_compat
        assert spectra.backends._qt_compat is not None


_USE_THE_WIDGET = """
from spectra.backends import _qt_compat as qt
from spectra.backends.backend_qtagg import SpectraWidget

app = qt.QApplication([])
box = qt.QWidget()
layout = qt.QVBoxLayout(box)
hint = qt.QLabel("a line of text")
layout.addWidget(hint)
widget = SpectraWidget(600, 400)
layout.addWidget(widget)
canvas, toolbar = widget.canvas, widget.toolbar
print("icons", not any(a.icon().isNull() for a in toolbar._actions.values()))
top, bottom = widget.axes(2, 1, 1), widget.axes(2, 1, 2)
for ax in (top, bottom):
    ax.line(list(range(11)), list(range(11)))
box.resize(640, 700)
box.show()
app.processEvents()
canvas._render_frame()
print("hint is one line", hint.height() < 60)

kinds = getattr(qt.QtCore.QEvent, "Type", qt.QtCore.QEvent)

def mouse(kind, x, y):
    at = qt.QPointF(x, y)
    none, left = qt.Qt.NoButton, qt.Qt.LeftButton
    event = qt.QMouseEvent(getattr(kinds, kind), at, at, none if kind == "MouseMove" else left,
                           none if kind == "MouseButtonRelease" else left, qt.Qt.NoModifier)
    qt.QApplication.sendEvent(canvas, event)

def drag(x0, y0, x1, y1):
    mouse("MouseMove", x0, y0)
    mouse("MouseButtonPress", x0, y0)
    mouse("MouseMove", (x0 + x1) / 2, (y0 + y1) / 2)
    mouse("MouseMove", x1, y1)
    global rectangle
    rectangle = getattr(canvas, "_zoom_rect", None)
    mouse("MouseButtonRelease", x1, y1)
    for _ in range(100):   # the end of the zoom's animation
        canvas.surface.update(0.02)

def view():
    return [v for ax in (top, bottom) for v in (*ax.get_xlim(), *ax.get_ylim())]

def span(ax):
    return ax.get_xlim()[1] - ax.get_xlim()[0]

w, h = canvas.width(), canvas.height()
start = view()
drag(w * 0.5, h * 0.7, w * 0.6, h * 0.75)   # the lower plot
moved = view()
print("pan", abs(span(bottom) - 11) < 0.01 and moved[:4] == start[:4] and moved != start)
print("no rectangle", rectangle is None)
print("coordinates", toolbar._coord_label.text().startswith("x="))
toolbar._actions["back"].trigger()
print("back", view() == start)
toolbar._actions["forward"].trigger()
print("forward", view() == moved)
toolbar._actions["zoom"].trigger()
print("one mode", not toolbar._actions["pan"].isChecked())
drag(w * 0.4, h * 0.65, w * 0.6, h * 0.8)
print("zoom", span(bottom) < 5 and rectangle is not None and canvas._zoom_rect is None)
toolbar._actions["back"].trigger()
toolbar._actions["back"].trigger()
print("back to the start", view() == start)
"""


@pytest.mark.parametrize("binding", ["PyQt6", "PySide6", "PyQt5", "PySide2"])
def test_widget_navigation(binding):
    """In a process of its own: only one binding fits in one."""
    import importlib.util
    import os
    import subprocess
    import sys

    if importlib.util.find_spec(binding) is None:
        pytest.skip(f"{binding} is not installed")
    try:
        from spectra._embed import _load_lib

        _load_lib()
    except (FileNotFoundError, OSError):
        pytest.skip("libspectra_embed not built")
    env = {**os.environ, "QT_API": binding.lower(), "QT_QPA_PLATFORM": "offscreen",
           "PYTHONPATH": os.path.join(os.path.dirname(__file__), "..")}
    r = subprocess.run([sys.executable, "-c", _USE_THE_WIDGET], env=env, capture_output=True,
                       text=True, timeout=120)
    assert r.returncode == 0, r.stderr
    wrong = [line for line in r.stdout.splitlines() if not line.endswith("True")]
    assert not wrong and r.stdout.count("True") == 10
