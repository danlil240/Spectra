"""sp.record() / Figure.record(): the clock, the files it leaves, and real videos.

The figure here is a stand-in that writes one grey PNG per frame, so no backend
is needed.  The videos are encoded and read back with the ffmpeg that record()
finds; test_ipc_roundtrip.py records real figures.
"""

import os
import struct
import subprocess
import sys
import zlib

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _record  # noqa: E402
from spectra._figure import Figure  # noqa: E402


def _ffmpeg():
    try:
        return _record.find_ffmpeg()
    except RuntimeError:
        return None


needs_ffmpeg = pytest.mark.skipif(_ffmpeg() is None, reason="ffmpeg not installed")


def grey_png(width, height, level):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    rows = (b"\0" + bytes([level, level, level, 255]) * width) * height
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


class GreyFigure(Figure):
    """Writes PNG files of one grey, which a test sets for each frame."""

    def __init__(self, width=64, height=48):
        super().__init__(None, 1)
        self.window = (width, height)   # the size of a figure saved without one
        self.level = 0
        self.saves = []

    def savefig(self, path, width=0, height=0, theme=None, **_):
        self.saves.append((width, height, theme))
        with open(path, "wb") as f:
            f.write(grey_png(width or self.window[0], height or self.window[1], self.level))
        return str(path)


def read_frames(path, width, height):
    """The grey in the middle of every frame of a video."""
    raw = subprocess.run(
        [_ffmpeg(), "-v", "error", "-i", str(path), "-fps_mode", "passthrough", "-f", "rawvideo",
         "-pix_fmt", "gray", "-"],
        check=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE).stdout
    assert len(raw) % (width * height) == 0
    middle = height // 2 * width + width // 2
    return [raw[i + middle] for i in range(0, len(raw), width * height)]


@needs_ffmpeg
@pytest.mark.parametrize("ending", ["mp4", "mov", "mkv", "webm", "gif", "MP4"])
def test_every_frame_is_in_the_video_in_order(tmp_path, ending):
    fig = GreyFigure()
    calls = []

    def callback(t, dt):
        calls.append((t, dt))
        fig.level = 20 * len(calls)

    out = fig.record(tmp_path / f"clip.{ending}", callback, duration=1.0, fps=10)

    assert out == str(tmp_path / f"clip.{ending}")
    assert calls == [(pytest.approx(i / 10), pytest.approx(0.1)) for i in range(10)]
    levels = read_frames(out, 64, 48)
    assert levels == [pytest.approx(20 * (i + 1), abs=4) for i in range(10)]
    assert os.listdir(tmp_path) == [f"clip.{ending}"]


@needs_ffmpeg
def test_an_odd_size_loses_its_last_row_and_column(tmp_path):
    out = GreyFigure(65, 49).record(tmp_path / "odd.mp4", lambda t: None, duration=0.2, fps=10)
    assert len(read_frames(out, 64, 48)) == 2


@needs_ffmpeg
def test_the_size_stays_when_the_window_is_resized(tmp_path):
    fig = GreyFigure(64, 48)

    def callback(t):
        if t > 0:
            fig.window = (200, 100)

    fig.record(tmp_path / "a.mp4", callback, duration=0.3, fps=10, theme="dark")
    assert fig.saves == [(0, 0, "dark"), (64, 48, "dark"), (64, 48, "dark")]


@needs_ffmpeg
def test_two_recordings_of_one_video_have_their_own_temporary_files(tmp_path):
    target = str(tmp_path / "a.mp4")
    first, second = (_record._VideoWriter(target, 10) for _ in range(2))
    try:
        assert first._part != second._part
        for level in (50, 50, 50):
            second.write(grey_png(64, 48, level))
            first.write(grey_png(64, 48, 200))
        second.finish()
        second.close()
        assert read_frames(target, 64, 48) == [pytest.approx(50, abs=4)] * 3
        first.finish()   # the last one to end is the one that stays
        assert read_frames(target, 64, 48) == [pytest.approx(200, abs=4)] * 3
    finally:
        first.close()
        second.close()
    assert os.listdir(tmp_path) == ["a.mp4"]


@needs_ffmpeg
def test_an_error_in_the_callback_is_raised_and_leaves_the_old_file(tmp_path):
    (tmp_path / "a.mp4").write_bytes(b"old")

    def callback(t):
        if t > 0.1:
            raise KeyError("broken")

    with pytest.raises(KeyError, match="broken"):
        GreyFigure().record(tmp_path / "a.mp4", callback, duration=1, fps=10)
    assert os.listdir(tmp_path) == ["a.mp4"]
    assert (tmp_path / "a.mp4").read_bytes() == b"old"


def test_an_error_of_ffmpeg_is_raised(tmp_path, monkeypatch):
    # Python does not know ffmpeg's options: it says so and ends with an error.
    monkeypatch.setattr(_record, "find_ffmpeg", lambda: sys.executable)
    with pytest.raises(RuntimeError, match="(?s)ffmpeg.*option"):
        GreyFigure().record(tmp_path / "a.mp4", lambda t: None, duration=10, fps=30)
    assert os.listdir(tmp_path) == []


@pytest.mark.parametrize("name, options, error", [
    ("a.txt", {}, r"\.mp4, \.mov, \.mkv, \.webm or \.gif"),
    ("a", {}, r"\.mp4, \.mov, \.mkv, \.webm or \.gif"),
    ("a.mp4", {"fps": 0}, "fps"),
    ("a.mp4", {"fps": float("nan")}, "fps"),
    ("a.mp4", {"duration": 0}, "duration"),
    ("a.mp4", {"duration": float("inf")}, "duration"),
    ("a.mp4", {"width": -1, "height": 10}, "width and height"),
])
def test_wrong_arguments_are_refused_before_the_first_frame(tmp_path, name, options, error):
    calls = []
    with pytest.raises(ValueError, match=error):
        GreyFigure().record(tmp_path / name, calls.append, **options)
    assert calls == []


def test_a_missing_folder_is_reported(tmp_path):
    with pytest.raises(FileNotFoundError, match="missing"):
        GreyFigure().record(tmp_path / "missing" / "a.mp4", lambda t: None)


def test_ffmpeg_comes_from_the_path_or_from_imageio_ffmpeg(monkeypatch):
    class Package:
        @staticmethod
        def get_ffmpeg_exe():
            return "/site-packages/ffmpeg"

    monkeypatch.setitem(sys.modules, "imageio_ffmpeg", Package)
    monkeypatch.setattr(_record.shutil, "which", lambda name: "/usr/bin/" + name)
    assert _record.find_ffmpeg() == "/usr/bin/ffmpeg"
    monkeypatch.setattr(_record.shutil, "which", lambda name: None)
    assert _record.find_ffmpeg() == "/site-packages/ffmpeg"
    monkeypatch.setitem(sys.modules, "imageio_ffmpeg", None)
    with pytest.raises(RuntimeError, match=r"spectra-plot\[video\]"):
        _record.find_ffmpeg()


def test_a_gif_has_at_most_50_frames_per_second():
    # Viewers slow down pictures that are shown for less than 20 ms.
    def filters(path, fps):
        args = _record.ffmpeg_arguments("ffmpeg", path, fps)
        return args[args.index("-vf") + 1]

    assert filters("a.gif", 60).startswith("fps=50,")
    assert "fps=" not in filters("a.gif", 50)
    assert "fps=" not in filters("a.mp4", 60)
