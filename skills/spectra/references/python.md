# Python patterns

## Figure files without a window

```python
import numpy as np
import spectra as sp

sp.use_inline()                    # same as SPECTRA_DISPLAY=inline; call before plotting
x = np.linspace(0, 10, 200)
sp.figure("Report")
sp.errorbar(x[::20], np.sin(x[::20]), yerr=0.1, label="measured")
sp.plot(x, np.sin(x), "k--", label="model")
sp.savefig("report.png", width=1920, height=1080)
sp.savefig("report.pdf")             # transparent=True: no background; vectors_only=True: no pictures of large series
```

Call `sp.figure()` before each new chart in a script. Otherwise the next plot call draws into
the current axes.

## Every plot call

Each also takes `color=` ("red", "#1f77b4", "tab:orange" or an RGB tuple) and `label=`.

| Call | Draws |
|---|---|
| `plot(y)`, `plot(x, y, "r--o")`, `plot(df)`, `plotn(y1, y2, labels=[...])` | Lines |
| `scatter(x, y, size=, marker=, c=values, cmap=)` | Points, optionally coloured by value |
| `step(x, y)`, `stairs(values)`, `stem(x, y)` | Steps and stems |
| `errorbar(x, y, yerr=, xerr=, fmt=, capsize=, ecolor=)` | Error bars |
| `fill_between(x, y1, y2)` | A band |
| `bar(x, heights, stacked=, corner_radius=)`, `barh(...)` | Bars. `x` may be names, `corner_radius` is in pixels |
| `hist(data, bins=, density=, cumulative=)` | Histogram |
| `boxplot([a, b])`, `violin_plot([a, b])` | Distributions |
| `imshow(grid, cmap=, vmin=, vmax=, extent=)` (row `i` at `y = rows - 1 - i`; in `spectra.pyplot` at `y = i`), `heatmap(grid, col_names=, row_names=)` | Grids |
| `contour(X, Y, Z, levels=)`, `contourf(...)` | Contours |
| `fplot(func, xmin, xmax)` | A Python function |
| `hline(y)`, `vline(x)` | Reference lines |
| `plot3(x, y, z)`, `scatter3(x, y, z)`, `surf(X, Y, Z, cmap=, edges=, contours=)` | 3D |
| `text(x, y, "note", bold=)`, `annotate("peak", xy=, xytext=)`, `title("t", bold=)` | Notes, title |

Axes and figures: `title`, `suptitle`, `xlabel`, `ylabel`, `xlim`, `ylim`, `xticks`, `yticks`,
`xscale("log")`, `yscale`, `grid`, `legend`, `colorbar(label=)`, `twinx()`, `subplot`,
`subplots(rows, cols, sharex=)`, `subplot3d`, `figure`, `tab`, `gcf`, `gca`, `clear`, `close`,
`close_all`. `xlim` and `ylim` take two numbers or one pair. Labels accept mathtext such as `$\alpha_1$`. Datetime x values give a date axis in UTC;
a `datetime` or `date` without a time zone is shown as given. Limits read back are Unix seconds.
`ax.keep_y_fitted = True` fits the y range to the samples in view, also after every zoom and pan in the window
(new in 0.9.1). `fig.time_zone = "Europe/Berlin"`, `"+02:00"` or `"UTC"` shows the date axes of a figure in that
time zone, with its name on the axis; `""` leaves the times as they are in the data (new in 0.9.1).

```python
import numpy as np
import spectra as sp

rng = np.random.default_rng(0)
x = np.linspace(0.1, 10, 80)
xx, yy = np.meshgrid(np.linspace(-2, 2, 60), np.linspace(-2, 2, 60))
zz = np.exp(-xx**2 - yy**2)

sp.style.use("paper")                 # default, paper, talk, minimal, dark-paper
sp.figure("Gallery", width=1500, height=900)
sp.subplot(2, 3, 1); sp.scatter(x, np.sin(x), c=x, cmap="viridis", size=6); sp.colorbar(label="x")
sp.subplot(2, 3, 2); sp.bar(["a", "b", "c"], [3, 7, 2])
sp.subplot(2, 3, 3); sp.boxplot([rng.normal(0, 1, 200), rng.normal(1, 2, 200)])
sp.subplot(2, 3, 4); sp.contourf(xx, yy, zz, levels=10)
sp.subplot(2, 3, 5); sp.plot(x, x, "b-", label="left"); sp.twinx(); sp.plot(x, np.exp(x), "r-", label="right")
sp.subplot(2, 3, 6); sp.loglog(x, x**3); sp.annotate("start", xy=(0.1, 0.001), xytext=(0.3, 1))
sp.savefig("gallery.png")

sp.figure("Surface")
sp.surf(xx, yy, zz, cmap="plasma", edges=True)
sp.savefig("surface.png")
```

## 3D view, light and transparency

`sp.subplot3d()` returns the axes, and a plot call returns the series. Change them with `set()`:

```python
import numpy as np
import spectra as sp

xx, yy = np.meshgrid(np.linspace(-2, 2, 60), np.linspace(-2, 2, 60))
ax = sp.subplot3d(1, 1, 1)
hill = sp.surf(xx, yy, np.exp(-xx**2 - yy**2), cmap="viridis")
ax.set(camera_azimuth=120, camera_elevation=25)      # degrees
ax.set(light_mode="Headlight", fog=0.3)              # light from the camera; fade with distance
hill.set(opacity=0.6)
sp.savefig("view.png")
```

| Property of the axes | Meaning |
|---|---|
| `camera_azimuth` (45), `camera_elevation` (30) | Where the camera stands. Azimuth 0 looks from +X, 90 from +Y, -90 from the front. For a view from the top use elevation 89.9: at 90 the tick labels jump |
| `camera_distance` (13.2) | Smaller is closer. Below about 10 the picture cuts the box off |
| `camera_projection` | `"Perspective"` or `"Orthographic"`. The size is then `camera_ortho_size` (10), smaller is larger: 6 fills the picture at an angle, 3 from the top or a side |
| `light_mode`, `lighting` | `"Fixed"` or `"Headlight"`; `lighting=False` shows the plain colours |
| `fog` (0) | 0 to 1. Far parts fade into the background |
| `equal_aspect`, `box_style` | Same scale on all three axes; `"Back"`, `"Full"` or `"None"` |

`ax.set_light_angles(azimuth, elevation)` turns the fixed light. Surfaces also take
`colormap_alpha=True` (low values become transparent), `wireframe=True` and `specular=`. `sp.surf`
without a `label` still shows a legend: `sp.legend(False)` hides it.

Keep the axes that `subplot3d()` returns. On 0.8.1 and older, `sp.gca()` after a 3D plot adds an empty
2D plot to the figure instead of returning the 3D axes.

## Hide the axes

`ax.show_axes(False)` leaves the data, title and legend: no frame, grid, ticks or labels. It works in 2D
and 3D, and `plt.axis("off")` does the same in `spectra.pyplot`. It needs 0.9.0 or newer;
older ones answer with a `BackendError` or have no such method.

## matplotlib-style code

```python
import spectra.pyplot as plt

fig, (left, right) = plt.subplots(1, 2, figsize=(10, 4))
left.plot([0, 1, 2, 3], [0, 1, 4, 9], label="x^2")
left.set_title("Line")
right.scatter([1, 2, 3], [3, 1, 2])
fig.savefig("two_panels.png", dpi=150)
```

With the pandas backend, save through the axes that pandas returns:

```python
import pandas as pd

pd.options.plotting.backend = "spectra"
df = pd.DataFrame({"a": [1, 3, 2], "b": [2, 1, 4]})
ax = df.plot(kind="line", title="Columns")
ax.figure.savefig("columns.png")
```

## Sliders

`sp.ifplot`, `sp.ihline` and `sp.ivline` add a slider that updates the plot. They need 0.7.0: on
older versions the slider appears but moving it does nothing. C++ has `spectra::knob` and Rust
`Figure::add_knob`.

## Animate

Create each series once, then change its data every frame. Do not call `plot` again in the loop:
that adds a new line each time.

| What you animate | Use |
|---|---|
| A 2D plot with the Easy API | `sp.live(update, fps=30)`, then `sp.show()` |
| A 3D plot, or a loop you control | your own loop with `sp.FramePacer` (below) |
| A `Session` figure with a fixed-rate callback | `sp.BackendAnimator` |
| A video file | `sp.record("out.mp4", update, duration=10)` (newer than 0.10.0; needs ffmpeg or `spectra-plot[video]`), C++ `record("out.mp4")`, or PNG frames from Python (below) |

**2D:**

```python
import numpy as np
import spectra as sp

x = np.linspace(0, 10, 500)
line = sp.plot(x, np.sin(x), label="wave")
sp.ylim(-1.2, 1.2)

def update(t):                         # t: seconds since the start
    line.set_data(x, np.sin(x + 2 * t))

sp.live(update, fps=30)                # duration=10 stops it after 10 s
sp.show()                              # keeps the updates running
```

**3D:** a growing line and a marker at its end.

```python
import numpy as np
import spectra as sp

t = np.linspace(0, 6 * np.pi, 600)
x, y, z = np.cos(t), np.sin(t), t / 10

ax = sp.subplot3d(1, 1, 1)
trail = sp.plot3(x[:1], y[:1], z[:1], label="path")
dot = sp.scatter3(x[:1], y[:1], z[:1], size=8, label="now")
ax.set_xlim(-1.2, 1.2)                 # fix the limits after the last plot call
ax.set_ylim(-1.2, 1.2)
ax.set_zlim(0, 2)

fig = sp.gcf()
pacer = sp.FramePacer(fps=30)
elapsed, length = 0.0, 10.0            # play the data in 10 s
while elapsed < length and fig.is_visible:
    k = min(int(elapsed / length * len(t)) + 1, len(t))
    trail.set_data_xyz(x[:k], y[:k], z[:k])
    dot.set_data_xyz(x[k - 1:k], y[k - 1:k], z[k - 1:k])
    elapsed += pacer.pace()            # waits, handles window events, returns the real time passed
sp.show()
```

- Choose the frame from the elapsed time, not from a loop counter, so that a slow computer skips
  frames and keeps the right speed.
- 3D series use `set_data_xyz(x, y, z)` and `append_xyz`; `set_data` and `append` are for 2D.
- Images, heatmaps and contours take new values with `series.set_data(z)`, in the same rows and
  columns.
- `line.set_max_points(n)` keeps the newest `n` points of a stream, so memory stays bounded.
- Set the limits yourself. Each `plot3` or `scatter3` call fits the 3D axes to its own data only,
  and updates do not move them.
- Do not use `sp.live` with a 3D plot on 0.6.0 and older: it adds an empty 2D plot to the figure.
- Check `fig.is_visible` so the loop ends when the user closes the window.
- Use only the public names. `spectra._easy`, `_codec` and `_protocol` are internal and change
  between releases. `subplot3d` returns the axes, and `pace()` needs no session here.

**Without a display:** set `SPECTRA_DISPLAY=inline`, skip the pacer, and save the frames you want
with `sp.savefig(f"frame_{i:04d}.png", width=800, height=600)` after each update. `ffmpeg` can join
them into a video.

## Update loop with a session

```python
import math
import spectra as sp

session = sp.Session()
fig = session.figure("Wave")
ax = fig.subplot(1, 1, 1)
x = [i * 0.1 for i in range(100)]
line = ax.line(x, [0.0] * len(x), label="wave")
ax.set_xlim(0, 10)                 # ax.line does not fit the axes
ax.set_ylim(-1.2, 1.2)
fig.show()

pacer = sp.FramePacer(fps=30)
t = 0.0
while fig.is_visible:              # false once the user closes the window
    t += pacer.pace(session)
    line.set_data(x, [math.sin(v + t) for v in x])
session.close()
```

## Change plots after they are drawn

Every plot call returns a series:

```python
import spectra as sp

session = sp.Session()
fig = session.figure("Edit", width=1200, height=700)
ax = fig.subplot(1, 1, 1)
series = ax.plot([0, 1, 2], [0, 1, 4], label="a")
series = series[0] if isinstance(series, (list, tuple)) else series
series.set_color(0.9, 0.2, 0.2)       # RGB from 0 to 1
series.set_line_width(3)
series.set_line_style("--")
series.set_marker_style("o")
series.set_opacity(0.8)
series.set_label("renamed")
with ax.batch() as b:                 # one round trip for several changes
    b.set_xlabel("time")
    b.set_ylabel("value")
    b.set_xlim(0, 2)
series.set(line_style=":", color="C1", show_in_legend=False)     # any property, one message
ax.set(minor_grid=False, tick_length=8, tick_color="gray")
fig.set(legend_position="TopLeft", margin_left=90)
ax.set(marked_ranges=[{"start": 0.5, "end": 0.8, "name": "Take-off"}])   # named bands behind the data
print(ax.properties())                # {name: type}; also on figures, series and annotations
fig.apply_style("talk")
png = fig.to_png()                    # PNG bytes, to show or send without a file
series.set_visible(False)
ax.clear()                            # or ax.remove_series(series.index)
session.close()
```

`set()` takes the names `properties()` lists (`x_limits`, not `xlim`) and raises `ValueError`, with the
nearest name, before it sends anything. Defaults and notes: `docs/python_properties.md`.

`sp.save_session(session, "s.json")` and `sp.restore_session(session, "s.json")` keep the figure
structure but not the data.

## Errors and logging

| Error | When |
|---|---|
| `ValueError`, `TypeError` | A wrong value, property or file type. Nothing was sent |
| `sp.BackendError` | Spectra refused the request; `.code` and the text say why. 404 "Figure not found": the figure was closed. 400 also covers a folder that does not exist |
| `sp.ConnectionError` | The backend did not start, or it has ended. Make a new `sp.Session()` |
| `sp.TimeoutError` | No answer in time. `SPECTRA_IPC_TIMEOUT=60` waits longer |
| `sp.SpectraError` | Catches the last three |

Write `sp.ConnectionError` and `sp.TimeoutError` with the `sp.`: Python's own errors of the same name
do not catch them.

```python
import spectra as sp

sp.set_log_level("INFO")              # or SPECTRA_LOG=DEBUG before the script starts
session = sp.Session()
fig = session.figure("Checked")
line = fig.subplot(1, 1, 1).plot([0, 1, 2], [0, 1, 4])
try:
    fig.savefig("/no/such/folder/a.png")
except sp.BackendError as error:
    print(error.code, error)
except sp.SpectraError as error:
    print("Spectra stopped:", error)
session.close()
```

When the backend itself fails, set `SPECTRA_DEBUG_LOG=/tmp/spectra.log` before the script starts and read
that file.

## Images without a backend

`spectra.embed` renders inside your process and returns pixels, which suits a web endpoint.
`render`, `render_multi`, `scatter`, `histogram` and `render_bar` take `width`, `height`,
`title`, `xlabel`, `ylabel` and `save`. The Linux wheel includes the library it needs; on macOS
it has to be built from source (`SPECTRA_EMBED_LIB`).

```python
import spectra.embed as spe

image = spe.render([0, 1, 2, 3], [0, 1, 4, 9], width=800, height=600, title="Squares",
                   save="embed.png")
print(image.width, image.height, len(image.data))     # RGBA bytes
```

## Jupyter and Qt

- Jupyter: `sp.plot` shows a PNG under the cell. For a canvas you can pan and zoom, run
  `pip install "spectra-plot[notebook]"`, create `sp.EmbedSurface(900, 420)`, plot on
  `surface.figure().subplot(1, 1, 1)` and make `surface` the last line of the cell.
- Another GUI toolkit, or a function of yours that runs on hover or click: [embedding.md](embedding.md#python).
- Qt (PyQt or PySide): `from spectra.backends.backend_qtagg import FigureCanvasSpectra,
  NavigationToolbarSpectra`. See
  https://github.com/danlil240/Spectra/blob/main/python/examples/qt_minimal.py

More scripts: https://github.com/danlil240/Spectra/tree/main/python/examples
