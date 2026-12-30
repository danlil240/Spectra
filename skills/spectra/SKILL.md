---
name: spectra
description: Plot data with Spectra, the GPU plotting library and app (pip package spectra-plot, `import spectra`, `spectra/easy.hpp`, Rust crate spectra-plot). Use when the user wants Spectra charts, live or streaming plots, CSV/MCAP/ULog files opened in the Spectra app, a running Spectra window controlled or screenshotted over MCP, or figures exported to PNG, SVG, PDF, an interactive HTML page, video or an interactive .spectra file from Python, C++ or Rust.
---

# Using Spectra

Spectra draws 2D and 3D plots on the GPU with Vulkan. It ships as a desktop app (`spectra`)
and as libraries for Python, C++20 and Rust. This skill covers using Spectra in the user's own
code and data work. It does not cover developing Spectra itself.

Written for Spectra 0.10.0. If `spectra --version` prints something newer, check
https://github.com/danlil240/Spectra/blob/main/CHANGELOG.md for renamed calls.

## Pick the route first

| The user wants | Use |
|---|---|
| A quick plot or a figure file from Python | Easy API (`import spectra as sp`) or `spectra.pyplot` |
| To port existing matplotlib code | `import spectra.pyplot as plt`, then run it and fix what it reports |
| Plots inside a C++ program | `#include <spectra/easy.hpp>` |
| Plots from Rust | the `spectra-plot` crate |
| A plot inside their own GUI, code that runs on hover or click, plain C, or a plot in a web page | [references/embedding.md](references/embedding.md) |
| A 3D plot turned, lit or see-through | the 3D view section for [Python](references/python.md#3d-view-light-and-transparency), [C++](references/cpp.md#3d-view-light-and-transparency) or [Rust](references/rust.md#3d-view-light-and-transparency) |
| To look at a CSV, MCAP or ULog file by hand | `spectra path/to/file` (opens the app) |
| An animation of data you already have | the Animate section for [Python](references/python.md#animate), [C++](references/cpp.md#animate) or [Rust](references/rust.md#animate) |
| Live data from a running process | `sp.live`, `append`, topics, or the UDP bridge (see Live data) |
| You to operate the app: arrange plots, analyse, restyle, screenshot | the built-in MCP server (see Drive the app) |
| Image files only, on a server or in CI | headless export (see Export) |
| A Spectra figure file to open and browse later (`.spectra`) | a layout written by your script (see Save a .spectra file) |

## Install and check

Every route needs a working Vulkan 1.2 driver (Mesa, NVIDIA, AMD, Intel, or MoltenVK on macOS).
A machine with no GPU can use Mesa's software driver (`mesa-vulkan-drivers` on Ubuntu,
lavapipe/llvmpipe). It works but is slow, and Spectra logs a warning that says so.

**Start with pip.** It gives the Python API, the `spectra` app and the backend that Rust needs, on
Linux x86_64, macOS and Windows x64. In a virtual environment it changes nothing else on the system:

```bash
pip install spectra-plot
spectra --version
```

No compiler or Vulkan SDK is needed. The Windows package does not contain the app, so there is no
`spectra` command; its installer is on the releases page.

**Before you run any command with `sudo`, show it to the user and wait for their yes.** It changes
the whole system, not only their project.

**C++ on Ubuntu 22.04 / 24.04 / 26.04:** only C++ programs need the system package. It contains the
app, the headers, the static libraries and the CMake package. These commands add the Spectra signing
key and APT repository to the system, then install from it:

```bash
curl -fsSL https://danlil240.github.io/Spectra/apt/spectra-archive-keyring.asc \
  | sudo gpg --dearmor -o /etc/apt/keyrings/spectra.gpg
echo "deb [signed-by=/etc/apt/keyrings/spectra.gpg] https://danlil240.github.io/Spectra/apt $(lsb_release -cs) main" \
  | sudo tee /etc/apt/sources.list.d/spectra.list
sudo apt update && sudo apt install spectra libvulkan-dev
```

`libvulkan-dev` is needed to build against the package: without it `find_package(spectra)`
fails with "Could NOT find Vulkan". Other platforms: the release page has `.rpm`, AppImage,
macOS and Windows packages (https://github.com/danlil240/Spectra/releases/latest), or build
from source with the steps in the README.

**Rust:** the crate is not on crates.io. Add it from the Git tag that matches the installed
Spectra. The crate starts `spectra-backend` from `PATH`, which the pip package provides:

```bash
cargo add spectra-plot --git https://github.com/danlil240/Spectra --tag v0.10.0
```

## Python

The Easy API is the default. The first plot call opens a window; `sp.show()` at the end of a
script waits until the user closes it.

```python
import numpy as np
import spectra as sp

x = np.linspace(0, 10, 500)
sp.subplot(2, 1, 1)
sp.plot(x, np.sin(x), "r-", label="sin")     # MATLAB format strings: "r--o", "g^", "k:"
sp.title("Sine")
sp.subplot(2, 1, 2)
sp.plot(x, np.cos(x), label="cos")
sp.xlabel("t (s)")
sp.show()
```

- A `label=` turns the legend on; no `legend()` call is needed.
- `sp.plot(df)` draws one line per DataFrame column, with a date-time x axis for a
  `DatetimeIndex`. `pd.options.plotting.backend = "spectra"` makes `df.plot(...)` use Spectra
  (line, scatter, bar, barh, hist, box, area).
- Other calls: `scatter`, `step`, `errorbar`, `fill_between`, `bar`, `barh`, `hist`, `boxplot`,
  `violin_plot`, `stem`, `imshow`, `heatmap`, `contour`, `contourf`, `colorbar`, `twinx`,
  `semilogx`/`semilogy`/`loglog`, `plot3`, `scatter3`, `surf`, `text`, `annotate`, `tab`
  (a new tab in the same window), `figure` (a new window).
- `spectra.pyplot` follows matplotlib: plot calls only build the figure, and a window opens
  on `plt.show()`, `plt.pause()` or after `plt.ion()`. `plt.subplots`, `ax.set_*`, `plt.savefig`
  and friends work. A matplotlib call Spectra lacks raises `AttributeError` or
  `NotImplementedError` (the latter says what to use instead): tell the user which call was
  missing rather than working around it silently.
- In Jupyter, figures render inline as PNGs under the cell and `sp.show()` never blocks.
  `sp.use_window()` switches to native windows.
- `sp.Session()` gives full control (several figures, explicit ids). With a session, plot
  with `ax.plot(...)`, which fits the axes to the data. The lower-level `ax.line(x, y)` and
  `series.set_data(...)` leave the limits at 0..1, so call `ax.set_xlim` / `ax.set_ylim` after
  them.

All plot calls, 3D views, restyling, errors and logging, Jupyter and Qt are in [references/python.md](references/python.md).

## C++

```cpp
#include <spectra/easy.hpp>
#include <cmath>
#include <vector>

int main() {
    std::vector<float> x(500), y(500);
    for (size_t i = 0; i < x.size(); ++i) { x[i] = i * 0.02f; y[i] = std::sin(x[i]); }
    spectra::plot(x, y, "r--").label("sin");
    spectra::title("Hello");
    spectra::xlabel("t (s)");
    spectra::show();          // opens the window and runs until it is closed
}
```

```cmake
cmake_minimum_required(VERSION 3.20)
project(myplot CXX)
set(CMAKE_CXX_STANDARD 20)
find_package(spectra REQUIRED)
add_executable(myplot main.cpp)
target_link_libraries(myplot PRIVATE spectra::spectra)
```

The Easy API also has `scatter`, `step`, `hist`, `bar`, `boxplot`, `violin`, `imshow`,
`heatmap`, `contour`, `contourf`, `plot3`, `scatter3`, `surf`, `subplot`, `tab`, `figure`,
`xlim`/`ylim`, `grid`, `legend` and `twinx`. For the full call list, 3D views, sliders, very large
data, the `App`/`Figure`/`Axes` objects, video and pixels in memory, see
[references/cpp.md](references/cpp.md).

## Rust

```rust
use spectra_plot::{linspace, Session};

fn main() -> spectra_plot::Result<()> {
    let session = Session::new()?;                  // finds or starts spectra-backend
    let fig = session.figure("Waves")?;
    let ax = fig.subplot(1, 1, 1)?;
    let x = linspace(0.0, 10.0, 500);
    let y: Vec<f64> = x.iter().map(|v| v.sin()).collect();
    ax.plot(&x, &y, "r--")?.set_label("sin")?;
    ax.set_title("Hello from Rust")?.legend(true)?;
    fig.savefig("waves.png")?;                      // or .svg / .pdf, rendered offscreen
    session.show()                                  // blocks until the window is closed
}
```

The API mirrors the Python session API. See [references/rust.md](references/rust.md).

## Open data files

The app opens tables (CSV and other text, `.xlsx`, `.npy`/`.npz`, `.mat` up to version 7), MCAP
(JSON and ROS 2 CDR, no ROS install needed) and PX4 ULog files.
This is for a person to explore by hand, not for scripted plots:

```bash
spectra flight.csv            # opens the column picker; drag columns onto plots
spectra run.npz               # the same for the arrays of numpy.savez
spectra run.mcap              # opens the log browser
spectra --layout dash.spectra # reopens a saved dashboard against fresh data
spectra --layout dash.spectra today.ulg   # draws it from another CSV file, ULog or MCAP recording
spectra --layout dash.spectra --export report.pdf today.csv   # writes its figures to a file, no window
```

`--export` (`.png`, `.svg`, `.pdf` or `.html`, repeatable) needs no display and never asks anything: use it to
check a layout that you wrote, or for reports from new CSV files. `--size 3.5x2.5in`, `--dpi 600`
and `--theme dark` go with it. It returns 1 and names on stderr what is missing.

When the user wants a specific chart from a file, read the file yourself (pandas, numpy,
csv) and plot it with the Python, C++ or Rust API. That is repeatable and can be exported.

A layout file (**File > Export > Shareable Layout**) saves a dashboard with the location of
its data but not the data. A workspace (**File > Save**) saves the data too. Both use the
`.spectra` extension.

## Save a .spectra file

When the user asks for a "Spectra figure", a "figure file" or something to browse, they mean a
`.spectra` file that opens in the app with zoom, pan and all tabs, not a PNG. `savefig` cannot
write one, and Python, C++ and Rust have no call for it. Two ways work:

- **You write the file, no window needed:** save the data as CSV and write a small JSON layout
  that points at it. It holds any number of tabs, subplots, colours and limits. Copy the script in
  [references/data-and-live.md](references/data-and-live.md#write-a-spectra-file-from-a-script).
  The user opens it with `spectra --layout compare.spectra`. The same page shows how to turn it
  into a single file with the data inside.
- **The user saves it:** run a normal plot script that ends in `sp.show()`, and ask them to press
  Ctrl+S in the window. That saves every tab with its data.

Do not build a multi-plot figure with the MCP tool `add_series` (it only reaches the first
axes), and do not write the binary workspace format or talk to the socket by hand.

## Live data

Pick by where the data comes from:

1. **Inside the plotting script:** `sp.live` runs a callback on a background thread.

   ```python
   import math, spectra as sp
   sp.live(lambda t: math.sin(t), fps=30, title="Sine", label="sin(t)")
   sp.show()
   ```

   The callback may return a number (appended at time `t`, x follows the last 10 s), an
   `(x, y)` pair, or update series itself. `sp.stop_live()` stops it. It is for 2D plots: for 3D, use
   the loop in [references/python.md](references/python.md#animate).

2. **Your own loop:** keep a series and call `series.append(x, y)`, or `set_data(x, y)` to
   replace it. Pace the loop with `sp.FramePacer(fps=30).pace()` so window events keep flowing.
   matplotlib-style `plt.ion()` + `line.set_ydata(...)` + `plt.pause(1/30)` also works.
   In C++ use `spectra::on_update([&](float dt, float t) { line.append(t, value); })` before
   `spectra::show()`. In Rust use `series.append(&[t], &[y])` with `FramePacer`.

3. **Another process (C++, Python or Rust):** publish a named topic, then plot it.

   ```python
   pub = sp.Publisher("imu/accel_x", unit="m/s^2")   # in the producer
   pub.publish(t, value)                             # or lists for a batch

   ax = sp.figure().subplot(1, 1, 1)                 # in the viewer
   ax.subscribe_topic("imu/accel_x")
   sp.show()
   ```

   Topics keep recent samples while no window is open, and the user can also drag a topic
   from the app's Topics panel onto a plot. C++: `spectra::Publisher::create("name")` in
   `<spectra/topic.hpp>`. Rust: `Publisher::new("name")?` and `ax.subscribe_topic("name")?`.

4. **A device, another machine or a shell script:** the UDP bridge turns JSON or CSV
   datagrams into topics.

   ```bash
   spectra-backend --udp-bridge 9870        # or SPECTRA_UDP_BRIDGE=9870 spectra
   echo '{"t": 1.5, "imu": {"ax": 0.1}}' | nc -u -w0 127.0.0.1 9870   # topic udp/imu/ax
   ```

   It listens on 127.0.0.1 only unless an address is given. It has no authentication, so tell
   the user before binding `0.0.0.0`.

5. **A program that prints CSV, or a log file that grows** (new in 0.9.1): the first line has
   the column names, and the user picks the columns in the window that opens.

   ```bash
   my_program | spectra -
   tail -f -n +1 log.csv | spectra -
   ```

   A plotted `.csv` is followed while it grows with **Follow** in the file's menu in the Data
   panel, or the command `data.follow_files`.

More on topics, layouts, workspaces, plugins and environment variables:
[references/data-and-live.md](references/data-and-live.md).

## Export figures

| Language | Call | Formats |
|---|---|---|
| Python | `sp.savefig("out.png")`, `fig.savefig(...)`, `plt.savefig(...)` | PNG, SVG, PDF, HTML |
| C++ | `spectra::savefig("out.png")` | PNG, SVG, PDF, HTML |
| Rust | `fig.savefig("out.png")?` | PNG, SVG, PDF |

- Files are rendered offscreen at the figure's own size, not as a screenshot of the window.
  Python options: `width=`, `height=`, `dpi=`, `theme=` (`"dark"`, or `""` for the user's
  saved theme). Python file exports use the light theme by default. `savefig` also takes an
  `io.BytesIO`.
- C++ options: `spectra::savefig("out.png", {.width = 1920, .height = 1080, .theme = "dark"})`.
  It returns `false` when nothing was written, so check it.
- **HTML** is one page for any browser, offline too: zoom, pan, values at the pointer, legend clicks.
  Use it when the user wants to send somebody an interactive plot. It contains the data of all
  curves that it shows, so say that before the user shares it; hidden ones are left out. 3D plots
  are pictures in it.
- **No display (CI, servers, SSH):** in Python set `SPECTRA_DISPLAY=inline` (or call
  `sp.use_inline()`) before the first plot; then no window opens and `show()` returns at once.
  A `spectra.pyplot` script that only calls `savefig` needs nothing extra. In C++ call
  `spectra::use_headless()` first or set `SPECTRA_HEADLESS=1`. Without these, the Easy API
  warns or raises "cannot open a window: no display found".
- **Video:** C++ `fig.animate()...record("out.mp4")` (or `.webm`, `.gif`), with `ffmpeg`
  installed; `app.recording_failed()` after `app.run()` tells whether it worked. See
  [references/cpp.md](references/cpp.md).
- After writing a file, open it and look at it before telling the user it is done.

## Drive the app

The `spectra` app has a built-in MCP server. With it you can create figures and add data, run
about 175 commands (split views, fit, log axes, linked axes, data tips, statistics, spectrum,
themes, save, export), click and type, and take screenshots.

```bash
SPECTRA_AUTOMATION=1 spectra data.csv &
python3 scripts/spectra_mcp.py get_state                     # script in this skill's folder
python3 scripts/spectra_mcp.py wait_frames '{"count": 10}'   # tool name, then arguments as JSON
```

The script finds the running app and signs in by itself, so there is no token or port to handle. The
loop is: `get_state`, `execute_command`, `wait_frames`, then `get_figure_info` or
`capture_screenshot` to check the result. It is off by default and gives full control of the
app, so use it when the user asks you to operate Spectra. It also works for C++ programs, but
not for windows opened from Python or Rust: for those, `savefig` a copy and look at it.

Read [references/app-control.md](references/app-control.md) before using it. It has every tool,
the command list, how to add Spectra to Claude Code as an MCP server, and how to get through file
dialogs.

## When something fails

| Symptom | Cause and fix |
|---|---|
| "Selected a CPU (software) Vulkan device" | No GPU driver found, so it uses llvmpipe. Fine for files; for speed, install the GPU's Vulkan driver and unset `VK_ICD_FILENAMES`. |
| No Vulkan device at all | Install a Vulkan driver (`mesa-vulkan-drivers` on Ubuntu). Check with `vulkaninfo --summary`. |
| "cannot open a window: no display found" | Headless machine: use `SPECTRA_DISPLAY=inline` and `savefig`. |
| `spectra-backend native binary not found` | Run `pip install spectra-plot`, or set `SPECTRA_BACKEND_PATH`. |
| "this PC has no Vulkan (vulkan-1.dll)" | Install or update the graphics driver. |
| `find_package(spectra)` cannot find Vulkan | `sudo apt install libvulkan-dev`, after the user agrees. |
| A topic plot stays empty | The topic name must match exactly; list topics in the app's Topics panel. Python's `subscribe_topic` needs the publisher to have declared the topic first. |
| `import spectra` works but `sp.plot` is missing | Broken install: Python found an empty `spectra` folder. Check `spectra.__file__` (it must not be `None`), then `pip install --force-reinstall spectra-plot`. |
| A few spikes flatten the rest of the plot | Set `ylim` from the data that matters and tell the user what is cut off. |
| "Restore unsaved changes …?" covers the app | Earlier unsaved work, maybe the user's. Press Escape and tell them; see [app-control.md](references/app-control.md#quitting-and-work-that-was-not-saved). |
| `show_axes` or `axes_visible` is unknown | It is new in 0.9.0: update Spectra. |
| An empty 2D plot appears on a 3D figure | Python 0.8.1 and older: `sp.gca()` made it. Use the axes from `sp.subplot3d()`. |
| Session plot shows only 0..1 | `ax.line` / `set_data` do not fit limits; use `ax.plot` or set limits. |

Report bugs at https://github.com/danlil240/Spectra/issues with `spectra --version`, the OS
and GPU, and a minimal script.

## Out of scope

PX4 flight-log tools (`spectra-px4`) and ROS 2 tools (`spectra-ros`) are separate add-ons with
their own docs: https://danlil240.github.io/Spectra/px4-adapter.html and
https://danlil240.github.io/Spectra/ros2-adapter.html. Building, testing or changing Spectra
itself is covered by CONTRIBUTING.md in the repository.
