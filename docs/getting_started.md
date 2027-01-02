# Getting Started with Spectra

Spectra is a GPU-accelerated plotting library for C++20, built on Vulkan 1.2+.

## Prerequisites

- **C++20 compiler**: GCC 13+, Clang 17+, or MSVC 2022+
- **CMake**: 3.20+
- **Vulkan development files**: `libvulkan-dev` on Linux, LunarG Vulkan SDK on Windows, or `vulkan-headers` + `vulkan-loader` on macOS
- **glslangValidator**: `glslang-tools` on Linux or `glslang` on macOS
- **GLFW**: optional as a system package; if missing, Spectra fetches/builds it automatically for windowed builds

For released binaries, the requirements are smaller than for source builds:

- **`.deb` / `.rpm` packages**: do not manually install `-dev` packages first; use the package manager and let it resolve runtime dependencies
- **AppImage**: usually only requires a working Vulkan-capable driver/runtime on the host
- **Python wheel**: no compiler or Vulkan SDK required on the target machine, but the backend still needs a working Vulkan runtime/driver

## Building

For the complete list of build dependencies and CMake options, see
[`BUILD_ENVIRONMENT.md`](../BUILD_ENVIRONMENT.md).

Ubuntu/Debian source-build dependencies:

```bash
sudo apt install build-essential cmake git libvulkan-dev libglfw3-dev glslang-tools
```

To draw without a display, build as usual and set `AppConfig::headless`: figures are then drawn offscreen and saved, and no window opens.

```bash
# Clone the repository
git clone https://github.com/danlil240/Spectra.git
cd Spectra

# Configure and build
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

### Build Options

| Option | Default | Description |
|--------|---------|-------------|
| `SPECTRA_USE_GLFW` | `ON` | GLFW windowing (turn off only for `SPECTRA_USE_SDL3=ON`) |
| `SPECTRA_USE_FFMPEG` | `ON` | Enable video export via ffmpeg pipe |
| `SPECTRA_USE_EIGEN` | `ON` | Enable Eigen vector adapters |
| `SPECTRA_BUILD_EXAMPLES` | `ON` | Build example programs |
| `SPECTRA_BUILD_TESTS` | `ON` | Build unit tests and benchmarks |
| `SPECTRA_BUILD_BENCHMARKS` | `OFF` | Build performance benchmarks |
| `SPECTRA_BUILD_GOLDEN_TESTS` | `ON` | Build golden image regression tests |

## Deployment Options

### One line (Linux and macOS)

```bash
curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh
```

Ubuntu 22.04, 24.04 and 26.04 get the package from the APT repository (with `sudo`). Other x86_64 Linux systems with
glibc 2.35 or newer, and Macs with Apple Silicon, macOS 15 or newer and Homebrew, get the app in `~/.local`. Run it
again to update. Options go after `sh -s --`: `--user`, `--prefix DIR`, `--version X`, `--uninstall`.

### One line (Windows)

In PowerShell:

```powershell
irm https://danlil240.github.io/Spectra/install.ps1 | iex
```

The app goes into `%LOCALAPPDATA%\Programs\Spectra`, the Start menu and the `PATH` of your user, without administrator
rights. Run it again to update. To remove it, use **Settings > Apps**. Options go after
`& ([scriptblock]::Create((irm https://danlil240.github.io/Spectra/install.ps1)))`: `-InstallDir DIR`, `-Version X`, `-Uninstall`.

### Debian / Ubuntu package

```bash
sudo apt update
sudo apt install ./spectra_<version>_amd64.deb
```

To compile C++ programs that use Spectra, also install `spectra-dev_<version>_amd64.deb`.

Do not preinstall `libvulkan-dev`, `libglfw3-dev`, or other `-dev` packages for `.deb` installation. Those are source-build dependencies. The Debian package metadata is expected to pull runtime libraries automatically.

### AppImage

AppImage is the lowest-friction Linux artifact for end users. It bundles most user-space libraries, but still requires a working Vulkan-capable driver/runtime on the host system.

Take `Spectra-<version>-x86_64.AppImage`: it runs on distributions with glibc 2.35 or newer (Ubuntu 22.04 and later). The files that name an Ubuntu version need that version or newer.

### Python wheel

```bash
pip install spectra-plot
```

Python wheels do not require a compiler, CMake, or Vulkan SDK on the target machine. They still require the target machine to have working Vulkan runtime support. The wheel also installs the `spectra` command, which starts the desktop app.

The Windows wheel does not contain the app, so there is no `spectra` command. Plot windows, live data
and `savefig` work as on Linux and macOS.

### ROS 2 add-on

`spectra-ros` is an `apt` package for ROS 2 Jazzy on Ubuntu 24.04 and, from Spectra 0.9.2 on, for
ROS 2 Lyrical on Ubuntu 26.04. Elsewhere it is a source build. The Python wheel does not contain it, but
both can be installed side by side. The steps are in
[Install spectra-ros](https://danlil240.github.io/Spectra/ros2-adapter.html#install).

## Quick Start

### Windowed Line Plot

```cpp
#include <spectra/spectra.hpp>
#include <cmath>
#include <vector>

int main() {
    spectra::App app;
    auto& fig = app.figure({.width = 1280, .height = 720});
    auto& ax  = fig.subplot(1, 1, 1);

    // Generate data
    std::vector<float> x(200), y(200);
    for (size_t i = 0; i < x.size(); ++i) {
        x[i] = static_cast<float>(i) * 0.05f;
        y[i] = std::sin(x[i]);
    }

    ax.line(x, y).label("sin(x)").color(spectra::rgb(0.2f, 0.8f, 1.0f));
    ax.xlim(0.0f, 10.0f);
    ax.ylim(-1.5f, 1.5f);
    ax.title("My First Plot");
    ax.xlabel("X Axis");
    ax.ylabel("Y Axis");

    app.run();
    return 0;
}
```

### Headless PNG Export

```cpp
#include <spectra/spectra.hpp>
#include <cmath>
#include <vector>

int main() {
    spectra::App app({.headless = true});
    auto& fig = app.figure({.width = 1920, .height = 1080});
    auto& ax  = fig.subplot(1, 1, 1);

    std::vector<float> x(500), y(500);
    for (size_t i = 0; i < 500; ++i) {
        x[i] = static_cast<float>(i) * 0.02f;
        y[i] = std::sin(x[i]) * std::cos(x[i] * 0.5f);
    }

    ax.line(x, y).label("signal").color(spectra::rgb(0.1f, 0.7f, 0.3f));
    ax.title("Offscreen Export");
    ax.xlabel("X");
    ax.ylabel("Y");

    fig.save_png("output.png");
    app.run();
    return 0;
}
```

Headless exports always use the `"night"` theme and its default data palette, so a
script renders the same on every machine; `~/.config/spectra/settings.json` is ignored.
Choose a theme or palette explicitly with `AppConfig`, or opt in to the user's saved
settings:

```cpp
spectra::App app({.headless = true, .theme = "light", .data_palette = "colorblind"});
spectra::App user({.headless = true, .use_user_settings = true});   // honour settings.json
```

With windows open, `save_png()`, `save_svg()` and `save_pdf()` only ask for the file: it is written while the app
runs, and may not exist yet when the next frame starts. `App::flush_exports()` writes what is still waiting and
returns when it is done. Closing the app waits too.

Windowed apps keep using the user's saved theme unless `AppConfig::theme` /
`data_palette` are set.  `settings.json` lives in Spectra's config directory:
`$SPECTRA_CONFIG_DIR` if set, else `$XDG_CONFIG_HOME/spectra`, else `~/.config/spectra`.
Set `SPECTRA_CONFIG_DIR` to an empty directory to run a windowed app without saved settings.

### Own Themes

A theme is a JSON file in the `themes` folder of the config directory.  It is listed in
Settings > Appearance after a restart, or after **Reload** there:

```json
{
  "name": "sepia",
  "display_name": "Sepia",
  "colors": {
    "bg_canvas": "#f4efe6",
    "accent": [0.63, 0.19, 0.38, 1.0]
  }
}
```

A color is `"#rrggbb"`, `"#rrggbbaa"` or `[r, g, b, a]` with numbers from 0 to 1.  Colors that
the file leaves out are those of Light if `bg_canvas` is light, else those of Night.
**Export Theme...** in Settings writes a file with every color to start from; `name` must not be
that of a built-in theme.  Data palettes are files in the `palettes` folder, with an array:
`{"name": "warm", "colors": ["#ff8800", "#cc4400"]}`.

### Scatter Plot

```cpp
auto& ax = fig.subplot(1, 1, 1);
ax.scatter(x, y)
    .label("data points")
    .color(spectra::rgb(1.0f, 0.4f, 0.0f))
    .size(6.0f);
```

### Multiple Subplots

```cpp
auto& fig = app.figure({.width = 1920, .height = 1080});
auto& ax1 = fig.subplot(2, 1, 1);  // 2 rows, 1 col, position 1
auto& ax2 = fig.subplot(2, 1, 2);  // 2 rows, 1 col, position 2

ax1.line(x, y1).label("temperature").color(spectra::colors::red);
ax1.title("Temperature");

ax2.line(x, y2).label("pressure").color(spectra::colors::blue);
ax2.title("Pressure");
```

### Animation

```cpp
fig.animate()   // as often as the display shows a frame; .fps(30) sets another rate
    .on_frame([&](spectra::Frame& f) {
        float t = f.elapsed_seconds();
        // Update data each frame
        for (size_t i = 0; i < N; ++i) {
            y[i] = std::sin(x[i] + t);
        }
        series.set_y(y);
    })
    .play();

app.run();
```

### Long and Precise Data

Series keep `double` samples exactly when `float` cannot hold them, for example Unix times at 1 kHz. Pass doubles, and
read the samples back with `x_at()` and `y_at()`. `x_data()` and `y_data()` give one `float` array, which for doubles
and very long series is a rounded copy.

A `ChunkedLineSeries` is for streams that run for hours: it stores its samples in chunks and can limit its memory. A long line is
drawn from a summary that keeps every peak; `enable_lod(false)` draws from all samples.

```cpp
#include <spectra/chunked_series.hpp>

auto& line = ax.chunked_line();
line.set_memory_budget(64 * 1024 * 1024);           // bytes; the oldest points go first
line.append_batch(times, values);                   // two std::vector<double>, or float

double t0 = line.x_at(0);                           // stored value, relative to x_offset()
double absolute = line.x_offset() + t0;

for (std::size_t c = 0; c < line.storage_chunk_count(); ++c)
{
    const auto y = line.y_chunk(c);                 // a ChunkView: use y[k], or y.floats() / y.doubles()
    for (std::size_t k = 0; k < y.size(); ++k)
        sum += y[k];
}
```

A `ChunkView` is empty in `floats()` when the chunk holds doubles, and the other way round.

## Running Tests

```bash
# Build with tests
cmake -B build -DSPECTRA_BUILD_TESTS=ON
cmake --build build

# Run all unit tests
cd build && ctest --output-on-failure

# Run only golden image tests (requires Vulkan)
ctest --output-on-failure -L golden

# Update golden baselines
SPECTRA_UPDATE_BASELINES=1 ./golden_image_tests
```

## Running Benchmarks

```bash
cmake -B build -DSPECTRA_BUILD_BENCHMARKS=ON
cmake --build build
./build/bench_render
```

## Window Resizing

Spectra supports dynamic window resizing. When you resize a window:

1. The figure dimensions are automatically updated
2. The Vulkan swapchain is recreated with the new dimensions  
3. All subplot layouts are recomputed to fit the new size
4. Axes viewports are scaled proportionally

```cpp
// Create a resizable window
spectra::App app;
auto& fig = app.figure();
auto& ax = fig.subplot(1, 1, 1);   // subplot positions are 1-based

// ... add your data ...

fig.show();  // Window can be resized by the user
```

The plot will automatically scale to fill the resized window while maintaining aspect ratios and margins.

## Files, Saving and Recovery

In the Spectra app the **File** menu works on the window's `.spectra` file:

| Action | Shortcut | What it does |
|--------|----------|--------------|
| Open... | Ctrl+O | Opens a `.spectra` workspace, figure or layout, or a data file (CSV and other text, Excel, NumPy, MATLAB, ULog, MCAP). Dropping a file on the window does the same. |
| Open Recent | | Recently opened or saved files: `.spectra` workspaces and data files. |
| Save | Ctrl+S | Saves every figure tab of the window, with its data, to the window's `.spectra` file (asks for a name the first time). |
| Save As... | Ctrl+Shift+S | Saves under a new name. |
| Export > Export Figure... | Ctrl+Shift+E | PNG, SVG, PDF or an interactive HTML page of the active figure, with size, DPI, theme and a preview. |
| Export > Export Again | Ctrl+E | Repeats the last export; the first time it opens the dialog. |
| Export > CSV Data... | | The active figure's 2D line and scatter series and its states as CSV. |
| Export > Layout | | Data bindings only (topics, CSV columns), no data. |
| Close Figure | Ctrl+W | Closes the active figure; the last one returns to the start page. |
| Exit | Ctrl+Q | Quits. |

`spectra-px4` and `spectra-ros` start this app with their add-on, so its menus and keys are the ones
above. F12 takes a screenshot of the window, and **Help > Keyboard Shortcuts and Mouse
Gestures** (F1) lists every key. What else the app can do (panels, reading values, the Data Editor, transforms,
export options, settings) is in [Using the App](using_the_app.md).

A dot in the window title and on a tab marks unsaved changes. Closing the window or
quitting with unsaved changes asks Save / Don't Save / Cancel. While there are unsaved
changes, Spectra autosaves them to `<config dir>/autosave/` about 5 seconds after you
stop editing (at most once a minute while you keep editing); if Spectra did not exit cleanly, the next start offers to restore them. Changes made by your
program (animation callbacks, data streamed from Python) are not counted as unsaved
edits. Neither are empty figures, nor a data file, saved figure, workspace or layout that you only opened.

A workspace remembers the data files that were open. When you open it again, the Data panel lists them as
*not loaded*; click one to read it and plot more from it.

### Comparing Several CSV Files

Files with the same columns, such as the runs of one test, are plotted together. Drop them on the window at
once, or name them on the command line:

```bash
spectra run1.csv run2.csv run3.csv
```

One column picker opens, with **Apply to all 3 files with these columns** ticked. Choose the columns and press
**Plot**: each column gets a subplot with one line per file, named after it (`speed (run2)`). A file has the
same colour in every subplot. A single column goes on one plot. The X axis, sorting and import options that you
choose are used for all files, and one Ctrl+Z takes the whole plot back.

- Clear the box to be asked for each file on its own. Files with other columns always are.
- A file that cannot be read, or in which a column of numbers is text, is named in a message. The others are plotted.
- To add a file to a comparison later, open it and choose **Plot into > Plots with the same columns**.
- To hide a file, right-click one of its curves or its legend entry and choose **Hide run2.csv in all plots**.
  This is not offered for bars and histograms. A click on the legend entry hides only that curve.
- Files are drawn at the times that are in them: runs that were recorded one after another do not start at the
  same point. Plot them against a column that counts from their own start.
- 3D plots show one file at a time.

### An X Axis from Several CSV Columns

When you open a CSV file, **X axis** in the column picker offers, besides the columns:

- **Seconds + fraction...** for a time that is split over two columns, such as the `sec` and
  `nanosec` of a ROS message. Choose both columns, and whether the fraction counts milliseconds,
  microseconds or nanoseconds. Columns with usual names are found for you.
- **Formula...** for anything else, e.g. `sec - 1767000000 + nanosec / 1e9` or `sqrt(x^2 + y^2)`.
  Type it, or put columns in with **Insert column**. The first values show below it while you type.

In a formula, characters that are not letters, digits or `_` become `_`: the column
`header.stamp.sec` is `header_stamp_sec`, and `400` is `_400`. `col3` is the third column, unless a
column has that name. `e`, `pi`, `inf` and `nan` are numbers: use `col3` for a column called so.
A text column can be compared with a word: `state == "STABLE" ? t : nan`.
A row where one of the columns is empty has no x. The formula is saved in layouts, and computed again
when the file is reloaded.

Times are 64-bit numbers: seconds since 1970 are exact to about 0.2 microseconds. Subtract the
start first, as in the example above, to keep every nanosecond.

## Python API

Spectra provides a Python client that communicates with the C++ backend via IPC
(Unix domain sockets). This lets you drive plots from Python scripts, Jupyter
notebooks, or any Python application.

### Installation

```bash
# Platform wheel from PyPI (bundles the desktop app, spectra-backend and spectra-window;
# on Windows without the desktop app)
pip install spectra-plot
spectra   # launch the desktop app

# From the project root: editable install of the Python sources only
# (uses ./build/spectra-backend from your CMake build)
pip install -e . -Cwheel.cmake=false
```

### Quick Start

```python
import spectra as sp

# Create a figure with a line plot
fig = sp.figure("My Plot")
ax = fig.subplot(1, 1, 1)
line = ax.line([0, 1, 2, 3], [0, 1, 4, 9], label="x²")

ax.set_xlabel("X")
ax.set_ylabel("Y")
ax.set_title("Quadratic")

fig.show()
sp.show()  # Block until window is closed
```

### Jupyter Notebooks

In a Jupyter kernel the Easy API (`sp.plot`, `sp.scatter`, ...) and `spectra.pyplot` render
**inline**: when a cell finishes, the figures it drew into appear under it as PNG images
(rendered offscreen by the backend, like `savefig`), and `sp.show()` returns immediately.

```python
import numpy as np
import spectra as sp

x = np.linspace(0, 10, 200)
sp.plot(x, np.sin(x), "r--o")   # MATLAB/matplotlib format string
sp.title("Inline")
```

`sp.use_window()` switches to native windows (for `sp.live()`, knobs and interactive
zooming), `sp.use_inline(width=..., height=..., theme=...)` switches back; the
`SPECTRA_DISPLAY=inline|window` environment variable sets the mode before the first plot.
`spectra.notebook` provides an interactive canvas widget instead of static images.

### When windows open, saving files, headless use

- **`spectra.pyplot`** follows matplotlib: plot calls only build the figure. A window opens on
  `plt.show()`, `plt.draw()`, `plt.pause()` or after `plt.ion()`. A script that only calls
  `plt.savefig()` opens no window. `plt.show(block=False)` returns at once.
- **Easy API** (`sp.plot`, `sp.scatter`, ...): the window opens with the first plot call, so a
  REPL session is live without `show()`; `sp.show()` at the end of a script waits until the
  windows are closed. A figure made with `sp.figure(show=False)` opens no window before
  `sp.show()`. A script that saves several figures without `sp.show()` gets windows for the first
  two at most, which close when it ends.
- **Sessions** (`sp.Session()`, `session.figure()`): nothing opens until `fig.show()`.
- **Headless** (CI, servers, the matplotlib "Agg" case): set `SPECTRA_DISPLAY=inline` (or call
  `sp.use_inline()`). No window is opened by any API and `show()` returns at once; `savefig`
  renders offscreen. Without a display and without this setting, `show()` raises an error that
  says so.
- **Files**: `savefig("plot.png" | ".svg" | ".pdf")` renders offscreen and returns once the file
  is written. In SVG and PDF files a series of more than 100,000 shapes is embedded as a picture, because viewers open
  such files slowly; `vectors_only=True` keeps the shapes. Files use the light theme unless you pass `theme=` (`"dark"`, a theme name, or `""`
  for the theme saved in the Spectra settings) or applied a plot style to the figure.
- **Text in SVG files** is set in the Inter font where it is installed, and in Helvetica or Arial elsewhere.
  `savefig("plot.svg", embed_font=True)` puts the letters it uses into the file (some 30-60 KB), so that it looks the
  same everywhere. PDF and HTML files always hold them.
- **Sizes in SVG files** are those of the screen, in SVG's own terms. Text of `fontsize` N has `font-size` N / 1.21,
  because Spectra counts the height of a line of text and SVG the em of the font. A line of width W has
  `stroke-width` W + 1: the soft edge it has on the screen.
- **Text outside the plot**: `text()` and `annotate()` cut off what lies outside the plot area. With `clip=False`
  (`clip_on=False` in `spectra.pyplot`) the text is drawn wherever its anchor is in the figure, for example
  `sp.text(0, 1.08, "a subtitle", clip=False)` above a plot whose y axis ends at 1.
- **Bold text**: `title("Sales", bold=True)`, `text(..., bold=True)` and `annotate(..., bold=True)`; in
  `spectra.pyplot` it is `fontweight="bold"`.
- **Round bars**: `bar(names, values, corner_radius=6)` rounds the end of each bar, by at most 6 pixels. Of stacked
  bars give each `bar()` the same radius: only the outermost bar is rounded.
- A series with a `label=` shows the legend; no `legend()` call is needed.
- `savefig` also takes a binary file object (`io.BytesIO()`), and string x values
  (`plt.plot(["mon", "tue"], [1, 3])`) become category ticks.
- pandas: `pd.options.plotting.backend = "spectra"` makes `df.plot(...)` draw with Spectra
  (kinds line, scatter, bar, barh, hist, box, area; `stacked=` works for areas, bars and
  lines, and areas are stacked unless you pass `stacked=False`).

```python
import spectra.pyplot as plt

fig, ax = plt.subplots()
ax.plot([0, 1, 2, 3], [0, 1, 4, 9], label="x²")
ax.set_xlabel("x")
fig.savefig("quadratic.png")              # no window is opened
```

`plt.subplots(subplot_kw={"projection": "3d"})` gives axes with `plot`, `scatter`, `plot_surface`,
`set_zlabel` and `view_init`. Of `plt.rcParams` the figure size and dpi, `lines.linewidth`,
`lines.markersize` and `font.size` have an effect. `plt.imshow` puts row `i` at `y = i`
like matplotlib: with row 0 at the top the y axis runs downwards. Up to 0.8.1 it did not, so remove code that turned
the rows round. (`sp.imshow` keeps y pointing up: row `i` is at `y = rows - 1 - i`.) Arguments that Spectra ignores give one
`UserWarning`, and whole features it lacks (`pie`, `quiver`, polar axes) `NotImplementedError`.

The matplotlib names are the canonical ones in every language (`hist`, `boxplot`, `violinplot`,
`savefig`, `errorbar`, `fill_between`, `step`); the older spellings (`histogram`, `box_plot`,
`violin` / `violin_plot`, `save_png`) remain as aliases. A `spectra.Axes` from a session has the
same plot calls as the Easy API: `ax.plot(x, y, "r--")`, `ax.step`, `ax.errorbar`,
`ax.fill_between`, `ax.hline` / `ax.vline`, `ax.boxplot`, `ax.hist`.

In C++ the Easy API (`spectra::plot(...)`, `spectra::show()`) opens windows in `show()`.
`spectra::use_headless()` or `SPECTRA_HEADLESS=1` runs it without windows, and
`spectra::savefig("plot.png")` renders the current figure offscreen at once.

### Live Plots

The shortest way is `sp.live`: the callback runs on a background thread at `fps`, and a
number it returns is appended to a line at time `t`. The view follows the last 10 s
(`window=`) until you zoom or pan; older values stay, to scroll back to.

```python
import math
import spectra as sp

sp.live(lambda t: math.sin(t), fps=30, title="Sine wave", label="sin(t)")
sp.show()          # keeps the script, and so the updates, running
```

The callback may also take `(t, dt)` or `(t, dt, ax)`, return an `(x, y)` pair, or update
series itself with `set_data` / `append`. `sp.stop_live()` stops all live plots. If the
callback raises, the error is printed once and that live plot stops.

To save an animation as a video, see [Record a Video](#record-a-video).

A stream that runs for hours needs a limit: `line.set_max_points(100_000)` keeps the newest
100,000 points of what `append` adds. The values of an image, heatmap or contour plot change in
place with `image.set_data(z)`.

A matplotlib-style update loop works as well (`spectra.pyplot`):

```python
import math
import spectra.pyplot as plt

plt.ion()                                   # plot calls open / update the window at once
x = [i * 0.1 for i in range(100)]
(line,) = plt.plot(x, [math.sin(v) for v in x])
for frame in range(200):
    line.set_ydata([math.sin(v + 0.1 * frame) for v in x])
    plt.pause(1 / 30)                       # waits and handles window events
```

With your own `Session`, pace the loop with `FramePacer` (it keeps reading backend events
while it waits, so `fig.is_visible` turns false when the window is closed):

```python
import math
import spectra as sp

session = sp.Session()
fig = session.figure("Live Stream")
ax = fig.subplot(1, 1, 1)
x = [i * 0.1 for i in range(100)]
line = ax.line(x, [0.0] * len(x), label="sin(x + t)")
ax.set_ylim(-1.2, 1.2)
fig.show()

pacer = sp.FramePacer(fps=30)
t = 0.0
while fig.is_visible:
    t += pacer.pace(session)                # returns the time since the last call
    line.set_data(x, [math.sin(xi + t) for xi in x])
session.close()
```

`pacer.pace()` without an argument uses the session of the easy API (`sp.plot` ...).

### Record a Video

`sp.record` takes the same callback as `sp.live` and writes a video instead of playing it. The ending of the name picks
the format: `.mp4`, `.mov`, `.mkv`, `.webm` or `.gif`.

```python
import numpy as np
import spectra as sp

x = np.linspace(0, 10, 500)
line = sp.plot(x, np.sin(x))
sp.ylim(-1.2, 1.2)

def update(t):                            # t: seconds since the start of the video
    line.set_data(x, np.sin(x + 2 * t))

sp.record("wave.mp4", update, duration=3, fps=30, width=1280, height=720)
```

`t` counts frames, not real time, so the video runs smoothly however long a frame takes to draw. The call returns when
the file is complete; an error in the callback ends it and leaves no file. Files use the light theme unless you pass
`theme="dark"`. `fig.record(...)` does the same for a figure of a session.

It needs the `ffmpeg` program: install it so that it is on the `PATH`, or run `pip install "spectra-plot[video]"`, which
brings one. Frames are drawn offscreen, so it also works on a server (`SPECTRA_DISPLAY=inline`).

### Fixed-Rate Callbacks

`BackendAnimator` calls `on_tick(t, dt, frame_num)` at a fixed rate while `session.show()`
waits. The callback runs on the thread that called `show()`.

```python
import math
import spectra as sp

session = sp.Session()
fig = session.figure("Animated")
ax = fig.subplot(1, 1, 1)
x = [i * 0.1 for i in range(100)]
line = ax.line(x, [0.0] * len(x))
ax.set_ylim(-1.2, 1.2)

def on_tick(t, dt, frame_num):
    line.set_data(x, [math.sin(xi + t) for xi in x])

animator = sp.BackendAnimator(session, fig.id, fps=60)
animator.on_tick = on_tick
animator.start()
fig.show()
session.show()      # ticks run here until the window is closed
animator.stop()
session.close()
```

### Batch Property Updates

```python
with ax.batch() as b:
    b.set_xlim(0, 10)
    b.set_ylim(-1, 1)
    b.set_xlabel("Time (s)")
    b.set_ylabel("Amplitude")
    b.grid(True)
```

### Any Property

`set()` on a figure, axes, series or text annotation takes every property Spectra saves, also the
ones without a method of their own, in one message:

```python
import spectra as sp

session = sp.Session()
fig = session.figure("Styled")
ax = fig.subplot(1, 1, 1)
line = ax.line([0, 5, 10], [0, 4, 1], label="signal")

fig.set(legend_position="TopLeft", margin_left=90)
ax.set(minor_grid=False, tick_length=8, x_limits=(0, 10), tick_color="gray")
line.set(width=3, line_style="--", color="C1", show_in_legend=False)
print(ax.properties())     # {name: type}
session.close()
```

[All properties, with their defaults](python_properties.md).

Limits also take one pair: `sp.xlim((0, 5))`, `ax.set_ylim((-1, 1))`.

`ax.show_axes(False)` leaves only the data and the title, without frame, grid, ticks and labels.

### Session Persistence

```python
# Save current session
sp.save_session(session, "my_session.json")

# Later: restore session structure (data must be re-populated)
new_session = sp.Session()
figure_ids = sp.restore_session(new_session, "my_session.json")
```

## Architecture Overview

![The parts of a figure, with the calls that make them](images/diagrams/data-model.png)

How they are drawn, and how scripts and windows talk to each other, is in the [diagrams](diagrams.html).

- **App**: Top-level container. Owns the Vulkan backend and renderer.
- **Figure**: A single plot window/image with configurable dimensions.
- **Axes**: A subplot within a figure. Owns series, axis limits, labels, grid.
- **Series**: Data to plot. `LineSeries` for line plots, `ScatterSeries` for scatter.

All rendering is GPU-accelerated via Vulkan. Headless mode uses an offscreen
framebuffer for server-side rendering and export.

## API Reference

See the [Doxygen documentation](api/html/index.html) for the full API reference.

Generate it locally:
```bash
doxygen docs/Doxyfile
open docs/api/html/index.html
```
