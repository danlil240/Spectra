"""Videos of a figure that changes: the frames go to ffmpeg one by one.

``Figure.record()`` and ``spectra.record()`` are the public side.
"""

import inspect
import math
import os
import shutil
import subprocess
import tempfile
import uuid
from typing import Callable, List, Optional

# What the encoder holds; the same endings as AnimationBuilder::record() in C++.
_ENDINGS = (".mp4", ".m4v", ".mov", ".mkv", ".avi", ".flv", ".ts", ".webm", ".gif")


def find_ffmpeg() -> str:
    """The ffmpeg program: the one on the PATH, else that of the package imageio-ffmpeg."""
    exe = shutil.which("ffmpeg")
    if exe:
        return exe
    try:
        import imageio_ffmpeg

        return imageio_ffmpeg.get_ffmpeg_exe()
    except (ImportError, RuntimeError):
        raise RuntimeError(
            "record() needs ffmpeg, which was not found. Install it and put it on the PATH, or "
            "run: pip install \"spectra-plot[video]\"") from None


def ffmpeg_arguments(exe: str, path: str, fps: float) -> List[str]:
    """The command that makes the video @p path of the PNG files on its standard input.

    It encodes like build_ffmpeg_command() in src/io/ffmpeg_command.hpp.
    """
    ending = os.path.splitext(path)[1].lower()
    filters = []
    if ending == ".gif":
        # A picture is shown for a whole number of 10 ms, and viewers slow down
        # those shown for less than 20 ms.  Each picture has its own 256 colours.
        if fps > 50:
            filters.append("fps=50")
        filters.append("split[a][b];[a]palettegen=stats_mode=single[p];[b][p]paletteuse=new=1")
        encoder = ["-c:v", "gif"]
    else:
        # Colour is stored at half the size, so an odd last row or column is cut
        # off.  Players take BT.709 for a video without a tag, ffmpeg converts to BT.601.
        filters += ["crop=trunc(iw/2)*2:trunc(ih/2)*2:0:0",
                    "scale=out_color_matrix=bt709:out_range=tv",
                    "setparams=color_primaries=bt709:color_trc=bt709"]
        encoder = ["-c:v", "libvpx-vp9" if ending == ".webm" else "libx264",
                   "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709",
                   "-color_trc", "bt709", "-color_range", "tv"]
        if ending == ".webm":
            encoder += ["-crf", "31", "-b:v", "0", "-deadline", "good", "-cpu-used", "4",
                        "-row-mt", "1"]
        if ending in (".mp4", ".m4v", ".mov"):
            encoder += ["-movflags", "+faststart"]   # plays in a browser before it is loaded
    return [exe, "-y", "-hide_banner", "-loglevel", "error", "-nostats",
            "-f", "image2pipe", "-c:v", "png", "-framerate", f"{fps:.6f}", "-i", "-",
            "-vf", ",".join(filters), *encoder, path]


class _VideoWriter:
    """An ffmpeg process.  The video gets its name when it is complete."""

    def __init__(self, path: str, fps: float) -> None:
        self._path = path
        # A name of its own: another recording may write the same video.  ffmpeg
        # makes the file, so it has the usual permissions, which mkstemp() narrows.
        self._part = os.path.join(os.path.dirname(path),
                                  f".spectra-{uuid.uuid4().hex}{os.path.splitext(path)[1]}")
        args = ffmpeg_arguments(find_ffmpeg(), self._part, fps)
        self._errors = tempfile.TemporaryFile()
        try:
            self._process = subprocess.Popen(
                args, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=self._errors,
                # No console window next to a program that has none.
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except BaseException:
            self._errors.close()
            raise

    def write(self, png: bytes) -> None:
        try:
            self._process.stdin.write(png)
        except OSError:   # ffmpeg has ended
            self._fail()

    def finish(self) -> None:
        try:
            self._process.stdin.close()
        except OSError:
            pass   # its exit code tells
        if self._process.wait() != 0:
            self._fail()
        os.replace(self._part, self._path)

    def close(self) -> None:
        """End ffmpeg, if it still runs, and remove a video that is not complete."""
        if self._process.poll() is None:
            self._process.kill()
            self._process.wait()
        try:
            self._process.stdin.close()
        except OSError:
            pass
        self._errors.close()
        if os.path.exists(self._part):
            os.remove(self._part)

    def _fail(self) -> None:
        code = self._process.wait()
        self._errors.seek(0)
        said = self._errors.read().decode("utf-8", "replace").strip()
        raise RuntimeError(f"ffmpeg could not write {self._path} (exit code {code}): {said}")


def frame_callback(callback: Callable) -> Callable:
    """@p callback, which takes (t), (t, dt) or (t, dt, ax), as a function of all three."""
    count = len(inspect.signature(callback).parameters)
    if count >= 3:
        return callback
    if count == 2:
        return lambda t, dt, ax: callback(t, dt)
    return lambda t, dt, ax: callback(t)


def record(fig, path, draw: Callable[[float, float], None], duration: float, fps: float,
           width: int, height: int, theme: Optional[str]) -> str:
    """Call ``draw(t, dt)`` for each frame of the video, and save @p fig after it."""
    target = check_arguments(path, duration, fps, width, height)
    with tempfile.TemporaryDirectory(prefix="spectra-record-") as folder:
        frame = os.path.join(folder, "frame.png")
        writer = _VideoWriter(target, fps)
        try:
            for i in range(max(1, round(duration * fps))):
                draw(i / fps, 1.0 / fps)
                fig.savefig(frame, width=width, height=height, theme=theme)
                with open(frame, "rb") as f:
                    png = f.read()
                # A window that is resized must not change the size of the video.
                width, height = (int.from_bytes(png[at:at + 4], "big") for at in (16, 20))
                writer.write(png)
            writer.finish()
        finally:
            writer.close()
    return target


def check_arguments(path, duration: float, fps: float, width: int, height: int) -> str:
    """The absolute path of the video; raises an error when it cannot be made."""
    target = os.path.abspath(os.path.expanduser(os.fspath(path)))
    if os.path.splitext(target)[1].lower() not in _ENDINGS:
        raise ValueError("the name of a video must end in .mp4, .mov, .mkv, .webm or .gif: "
                         f"{os.path.basename(target)!r}")
    for name, value in (("fps", fps), ("duration", duration)):
        if not (value > 0 and math.isfinite(value)):
            raise ValueError(f"record(): {name} must be greater than 0, got {value!r}")
    if width < 0 or height < 0:
        raise ValueError("width and height must be >= 0")
    if not os.path.isdir(os.path.dirname(target)):
        raise FileNotFoundError(f"no such folder: {os.path.dirname(target)}")
    find_ffmpeg()
    return target
