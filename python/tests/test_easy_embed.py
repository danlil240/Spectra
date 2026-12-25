"""Tests for the spectra.embed easy rendering API."""

import pytest
import os
import tempfile

# Skip render tests if libspectra_embed.so is not built.
try:
    from spectra._embed import _load_lib
    _load_lib()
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

class TestImage:
    """Test the Image container class."""

    def test_image_attributes(self):
        from spectra.embed import Image
        img = Image(b"\x00" * (10 * 10 * 4), 10, 10)
        assert img.width == 10
        assert img.height == 10
        assert img.stride == 40
        assert img.size_bytes == 400
        assert len(img) == 400
        assert bool(img) is True

    def test_image_empty(self):
        from spectra.embed import Image
        img = Image(b"", 0, 0)
        assert not img
        assert len(img) == 0


@_skip_embed
class TestRender:
    """Test the render() function."""

    def test_basic_line(self):
        from spectra.embed import render
        img = render([0, 1, 2, 3, 4], [0, 1, 4, 9, 16])
        assert img
        assert img.width == 800
        assert img.height == 600
        assert img.size_bytes == 800 * 600 * 4

    def test_custom_size(self):
        from spectra.embed import render
        img = render([0, 1, 2], [0, 1, 4], width=400, height=300)
        assert img.width == 400
        assert img.height == 300

    def test_non_blank_pixels(self):
        from spectra.embed import render
        img = render([0, 1, 2, 3, 4], [0, 1, 4, 9, 16])
        nonzero = sum(1 for b in img.data if b != 0)
        assert nonzero > 100, "Rendered image should not be blank"

    def test_save_png(self):
        from spectra.embed import render
        with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as f:
            path = f.name
        try:
            img = render([0, 1, 2, 3], [0, 1, 4, 9], save=path)
            assert img
            assert os.path.exists(path)
            assert os.path.getsize(path) > 0
        finally:
            if os.path.exists(path):
                os.unlink(path)

    def test_numpy_data(self):
        try:
            import numpy as np
        except ImportError:
            pytest.skip("numpy not installed")
        from spectra.embed import render
        x = np.linspace(0, 10, 100)
        y = np.sin(x)
        img = render(x, y)
        assert img
        assert img.width == 800

    def test_multiple_renders(self):
        from spectra.embed import render
        for _ in range(3):
            img = render([0, 1, 2], [0, 1, 4])
            assert img


@_skip_embed
class TestScatter:
    """Test the scatter() function."""

    def test_basic_scatter(self):
        from spectra.embed import scatter
        img = scatter([0, 1, 2, 3], [3, 1, 4, 2])
        assert img
        assert img.width == 800
        assert img.height == 600

    def test_scatter_save(self):
        from spectra.embed import scatter
        with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as f:
            path = f.name
        try:
            img = scatter([0, 1, 2, 3], [3, 1, 4, 2], save=path)
            assert img
            assert os.path.exists(path)
        finally:
            if os.path.exists(path):
                os.unlink(path)


@_skip_embed
class TestRenderMulti:
    """Test the render_multi() function."""

    def test_two_series(self):
        from spectra.embed import render_multi
        img = render_multi([
            ([0, 1, 2, 3], [0, 1, 4, 9], "quadratic"),
            ([0, 1, 2, 3], [0, 1, 2, 3], "linear"),
        ])
        assert img

    def test_fmt_and_label(self):
        from spectra.embed import render_multi
        img = render_multi([
            ([0, 1, 2, 3], [0, 1, 4, 9], "b-", "quadratic"),
            ([0, 1, 2, 3], [0, 1, 2, 3], "r--o", "linear"),
        ])
        assert img

    def test_no_labels(self):
        from spectra.embed import render_multi
        img = render_multi([
            ([0, 1, 2], [0, 1, 4]),
            ([0, 1, 2], [4, 1, 0]),
        ])
        assert img


class TestFormatStrings:
    """Format strings reach the series (QA M9: a 4-tuple's fmt became the label)."""

    class _Rec:
        def __init__(self):
            self.calls = []

        def __getattr__(self, name):
            return lambda *a: self.calls.append((name, a))

    def test_split_entries(self):
        from spectra.embed import _split_multi_entry
        assert _split_multi_entry(([1], [2])) == ([1], [2], None, None)
        assert _split_multi_entry(([1], [2], "lbl")) == ([1], [2], None, "lbl")
        assert _split_multi_entry(([1], [2], "r--", "lbl")) == ([1], [2], "r--", "lbl")
        with pytest.raises(ValueError):
            _split_multi_entry(([1],))

    def test_apply_fmt(self):
        from spectra.embed import _apply_fmt
        rec = self._Rec()
        _apply_fmt(rec, "r--")
        assert rec.calls == [("set_color", (1.0, 0.2, 0.2, 1.0)), ("set_line_style", ("dashed",))]
        rec = self._Rec()
        _apply_fmt(rec, "bo")
        assert ("set_marker_style", ("o",)) in rec.calls
        assert ("set_line_style", ("none",)) in rec.calls
        rec = self._Rec()
        _apply_fmt(rec, "g:")
        assert ("set_line_style", ("dotted",)) in rec.calls
        rec = self._Rec()
        _apply_fmt(rec, "m-.")
        assert ("set_line_style", ("dashdot",)) in rec.calls
        from spectra._embed import _LINE_STYLES, LINE_DASH_DOT

        # The C API maps these to spectra::LineStyle::DashDot / DashDotDot.
        assert _LINE_STYLES["dashdot"] == LINE_DASH_DOT == 4
        assert _LINE_STYLES["dashdotdot"] == 5
        rec = self._Rec()
        _apply_fmt(rec, "-")
        assert rec.calls == []
        with pytest.raises(ValueError):
            _apply_fmt(self._Rec(), "sin(x)")


@_skip_embed
class TestWithOptions:
    """Test rendering with title/xlabel/ylabel options."""

    def test_with_title(self):
        from spectra.embed import render
        img = render([0, 1, 2, 3], [0, 1, 4, 9], title="Test Plot")
        assert img

    def test_with_labels(self):
        from spectra.embed import render
        img = render([0, 1, 2], [0, 1, 4],
                     title="My Plot", xlabel="X", ylabel="Y")
        assert img


@_skip_embed
class TestImageSave:
    """Test Image.save() method."""

    def test_save_method(self):
        from spectra.embed import render
        img = render([0, 1, 2, 3], [0, 1, 4, 9])
        with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as f:
            path = f.name
        try:
            ok = img.save(path)
            assert ok
            assert os.path.exists(path)
            assert os.path.getsize(path) > 0
        finally:
            if os.path.exists(path):
                os.unlink(path)


def test_saving_without_pillow_writes_png_or_says_why(tmp_path, monkeypatch):
    import struct
    import sys
    import zlib

    from spectra.embed import Image

    monkeypatch.setitem(sys.modules, "PIL", None)
    data = bytes(range(2 * 3 * 4))   # 2 x 3 pixels
    path = tmp_path / "plot.png"
    assert Image(data, 2, 3).save(path)
    png = path.read_bytes()
    assert png[:8] == b"\x89PNG\r\n\x1a\n"
    assert struct.unpack(">IIBB", png[16:26]) == (2, 3, 8, 6)   # 8 bits, RGBA
    start = png.index(b"IDAT") + 4
    size = struct.unpack(">I", png[start - 8:start - 4])[0]
    rows = zlib.decompress(png[start:start + size])
    assert rows == b"".join(b"\0" + data[i:i + 8] for i in (0, 8, 16))
    with pytest.raises(ValueError, match="Pillow"):
        Image(data, 2, 3).save(tmp_path / "plot.webp")
    assert not (tmp_path / "plot.webp").exists()


@_skip_embed
@pytest.mark.parametrize("name", ["render", "scatter"])
def test_time_stamps_keep_their_seconds(name):
    """float32 holds seconds since 1970 in steps of 128 s."""
    import spectra.embed as spe

    x = [1.7667e9 + i for i in range(60)]
    y = [float(i % 7) for i in range(60)]
    img = getattr(spe, name)(x, y, width=400, height=300)
    background = img.data[:4]
    row = img.width * 4
    # Data ink: the saturated pixels.  They span most of the width.
    columns = {i % row // 4 for i in range(0, len(img.data), 4)
               if img.data[i:i + 4] != background
               and max(img.data[i:i + 3]) - min(img.data[i:i + 3]) > 90}
    assert max(columns) - min(columns) > 250
