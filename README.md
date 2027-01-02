<p align="center">
  <img src="https://raw.githubusercontent.com/danlil240/Spectra/main/icons/spectra_banner.png" alt="Spectra" width="600">
</p>

<h3 align="center">GPU-accelerated scientific plotting for C++20, Python and Rust</h3>

<p align="center">
  <a href="https://github.com/danlil240/Spectra/actions/workflows/ci.yml"><img src="https://github.com/danlil240/Spectra/actions/workflows/ci.yml/badge.svg?branch=main" alt="CI status"></a>
  <a href="https://pypi.org/project/spectra-plot/"><img src="https://img.shields.io/pypi/v/spectra-plot.svg" alt="PyPI version"></a>
  <a href="https://danlil240.github.io/Spectra/"><img src="https://img.shields.io/badge/docs-online-blue.svg" alt="Documentation"></a>
  <a href="https://github.com/danlil240/Spectra/blob/main/LICENSE"><img src="https://img.shields.io/badge/license-MIT-green.svg" alt="MIT license"></a>
</p>

<p align="center">
  <a href="https://danlil240.github.io/Spectra/">Documentation</a> ·
  <a href="https://danlil240.github.io/Spectra/getting-started.html">Getting Started</a> ·
  <a href="https://github.com/danlil240/Spectra/blob/main/examples/README.md">Examples</a> ·
  <a href="https://github.com/danlil240/Spectra/blob/main/python/examples/README.md">Python</a> ·
  <a href="https://github.com/danlil240/Spectra/blob/main/rust/README.md">Rust</a> ·
  <a href="https://github.com/danlil240/Spectra/blob/main/CHANGELOG.md">Changelog</a>
</p>

<p align="center">
  <img src="https://raw.githubusercontent.com/danlil240/Spectra/main/docs/images/hero/fourier-drone.webp" alt="The Spectra window: turning circles of a Fourier series draw a quadcopter in a 2D plot. The plot turns to 3D, and the drone takes off and flies over a rippling surface" width="100%"><br>
  <sub>A Fourier series draws a drone in 2D, the plot turns to 3D, and the drone takes off.</sub>
</p>

<p align="center">
  <code>pip install spectra-plot</code>
</p>

<p align="center">
  <img src="https://raw.githubusercontent.com/danlil240/Spectra/main/docs/images/hero/wave.gif" alt="The Spectra window: one line of a signal lifts into a ridge of lines, fills in to a lit 3D surface, flattens into a heatmap and returns to the line" width="49%">
  <img src="https://raw.githubusercontent.com/danlil240/Spectra/main/docs/images/hero/zoom.gif" alt="The Spectra window: a signal of 10 million points, zoomed in until 70 single samples show, and back out" width="49%"><br>
  <sub>Left: one signal as a line, a 3D surface and a heatmap. Right: 10 million points, from the whole signal down to single samples and back.</sub>
</p>

> **Status: 0.x public preview.** Spectra is usable today, but the API may change before 1.0.
> Feedback and bug reports are very welcome.

---

## What is Spectra?

Spectra is a plotting library and desktop app that draws everything on the GPU with Vulkan.
Call it from C++, Python or Rust, use it for static figures or live data, and embed it in Qt
apps, Jupyter notebooks or your own tools.

<p align="center">
  <img src="https://raw.githubusercontent.com/danlil240/Spectra/main/docs/images/screenshots/app_flight_log.png" alt="The Spectra app with a flight log: altitude, attitude and ground speed share one cursor, with the tool bar on the left and the inspector on the right" width="100%">
</p>

- **GPU rendering** — Vulkan 1.2+. Anti-aliased lines, 19 marker shapes, dash patterns and text
  are drawn on the GPU.
- **Real-time** — stream live data at display rate with cheap appends; NumPy arrays are sent
  without per-element copies.
- **2D and 3D in one library** — lines, scatter, statistics, surfaces and meshes with lighting,
  transparency, colormaps and an orbit camera.
- **MATLAB-style one-liners** — `spectra::plot(x, y, "r--o")` scales up to multi-window,
  multi-tab workspaces.
- **C++, Python and Rust** — a native C++20 library, plus Python and Rust clients that start the
  Spectra backend for you.
- **Headless export** — render PNG, SVG, PDF, HTML, GIF or MP4 without a window, for CI and batch jobs.
- **Open your data** — drop a CSV, Excel, NumPy, MATLAB, MCAP or ULog file on the window and drag fields onto plots;
  save the dashboard as a layout file and reopen it on new data.

## Why Spectra?

There are many good plotting tools. This is how Spectra compares with the ones people ask about
most. The short version: pick Spectra when you want GPU speed, live data and 3D from C++, Python or
Rust. Pick something else when you need a mature ecosystem or a pure-Python install.

| | Spectra | matplotlib | ImPlot | VisPy | pyqtgraph | PlotJuggler |
|---|---|---|---|---|---|---|
| Rendering | GPU (Vulkan) | CPU | GPU (via your ImGui backend) | GPU (OpenGL) | CPU, optional OpenGL | CPU / OpenGL (Qt) |
| Use from | C++20, Python and Rust | Python | C++ (inside Dear ImGui) | Python | Python | Desktop app + plugins |
| Live streaming | Yes | Limited | Yes | Yes | Yes | Yes |
| 3D | Yes (surfaces, meshes, lighting) | Basic (mplot3d) | Separate project (ImPlot3D) | Yes | Yes (OpenGL) | No |
| Ready-made app UI | Yes (inspector, timeline, workspaces) | No | No (you build it) | No | No | Yes |
| ROS2 / PX4 | Optional add-ons (preview) | No | No | No | No | Yes, mature |
| Publication output | PNG, SVG, PDF, GIF, MP4 | Excellent (PDF, SVG, PGF, ...) | Screenshots | PNG | PNG, SVG | Limited |
| Maturity and ecosystem | New (0.x) | Decades, huge | Mature | Mature | Mature | Mature in robotics |
| Install | pip wheel or apt, needs a Vulkan driver | Pure pip | Compile into your app | pip + OpenGL | pip + Qt | apt / snap / AppImage |

Where others are clearly better today: **matplotlib** for publication figures, documentation and
third-party packages; **ImPlot** if you already have a Dear ImGui app; **pyqtgraph** for a
pure-Python Qt stack with no GPU driver requirements; **PlotJuggler** for a battle-tested ROS
log viewer.

### How fast?

Time to redraw one 1600x900 frame of a line plot, rendered offscreen and read back to the CPU so
every library does the same work (median of 30 frames, lower is better). "Stream" replaces the
y data before each redraw, as live data does.

| Points | Spectra | matplotlib | pyqtgraph | Spectra, stream | matplotlib, stream | pyqtgraph, stream |
|---:|---:|---:|---:|---:|---:|---:|
| 10k | **1.2 ms** | 13.9 ms | 1.9 ms | **1.2 ms** | 13.9 ms | 3.3 ms |
| 100k | **1.1 ms** | 24.4 ms | 5.1 ms | **1.4 ms** | 20.8 ms | 7.1 ms |
| 1M | **1.1 ms** | 45.5 ms | 27.9 ms | **2.0 ms** | 47.8 ms | 39.5 ms |
| 10M | **1.1 ms** | 238.1 ms | 216.2 ms | **7.0 ms** | 273.6 ms | 323.1 ms |

Dense lines are reduced to what the screen can show (the first, last, lowest and highest point in
each pixel column), so a redraw costs about the same at 10k and 10M points without losing a
single spike. The stream columns include that pass on every update.

One machine: NVIDIA RTX 5080 (driver 621.47), Ryzen 9 9950X3D, Windows 11, Python 3.12, Spectra
0.10.0, matplotlib 3.11, pyqtgraph 0.14 with PySide6 6.12, average of five runs; matplotlib on Agg and
pyqtgraph on Qt's raster engine. Run it on your
own hardware with [`tools/bench_compare/bench_compare.py`](https://github.com/danlil240/Spectra/blob/main/tools/bench_compare/bench_compare.py);
results from other GPUs are very welcome in an issue.

---

## Quick start

**C++**

```cpp
#include <spectra/easy.hpp>

int main() {
    spectra::plot({0.f, 1.f, 2.f, 3.f, 4.f},
                  {0.f, 1.f, 0.5f, 1.5f, 2.f}, "c-o");
    spectra::title("Hello Spectra");
    spectra::show();
}
```

**Python**

```python
import spectra as sp
sp.plot([0, 1, 4, 9, 16, 25])
sp.show()
```

A slightly bigger Python example with two subplots:

```python
import spectra as sp
import numpy as np

x = np.linspace(0, 10, 500)

sp.subplot(2, 1, 1)
sp.plot(x, np.sin(x), label="sin")
sp.title("Sine")

sp.subplot(2, 1, 2)
sp.plot(x, np.cos(x), label="cos")
sp.title("Cosine")

sp.show()
```

Format strings work like MATLAB and matplotlib: `sp.plot(x, y, "r--o")` (red, dashed,
circle markers), `sp.plot(y, "g^")` (green triangles), or `linestyle=":"` / `marker="s"`.
`sp.plot(df)` draws one line per column of a pandas DataFrame, and `sp.savefig("out.png")` (or
`.svg`, `.pdf`) renders offscreen.

Coming from matplotlib? `import spectra.pyplot as plt` covers the common calls (`plt.subplots`,
`plt.plot`, `plt.errorbar`, `plt.imshow`, `plt.twinx`, `plt.savefig`, ...), so a lot of existing
plotting code runs with only the import changed.

In **Jupyter** the same calls draw inline: each cell's figures appear as PNG images under it,
and `sp.show()` never blocks the kernel. `sp.use_window()` switches to native windows,
`sp.use_inline()` back (or set `SPECTRA_DISPLAY=window|inline`); `spectra.notebook` gives a
live, pannable canvas instead.

Live streaming, 3D plots, statistical charts and the Session API are covered in the
[Feature Guide](https://danlil240.github.io/Spectra/features.html#python-api).

**Rust**

```rust
use spectra_plot::{linspace, Session};

let session = Session::new()?;
let ax = session.figure("Hello")?.subplot(1, 1, 1)?;
let x = linspace(0.0, 10.0, 500);
let y: Vec<f64> = x.iter().map(|v| v.sin()).collect();
ax.plot(&x, &y, "r--")?;
session.show()?;
```

The `spectra-plot` crate is a pure-Rust client for the Spectra backend (no C++ toolchain needed to
build it). Add it with
`cargo add spectra-plot --git https://github.com/danlil240/Spectra --tag v0.10.0`; see
[`rust/README.md`](https://github.com/danlil240/Spectra/blob/main/rust/README.md).

---

## Install

### Supported platforms

| Platform | Status | Notes |
|---|---|---|
| Linux x86_64 — Ubuntu 22.04 / 24.04 / 26.04 | **Supported** | X11 and Wayland. GCC 13+ or Clang 17+ to build from source. |
| macOS (Apple Silicon, via MoltenVK) | Experimental | Builds and runs in CI; expect rough edges. |
| Windows x64 | Experimental | Windows 10 1803 or newer. [One line](#windows-one-line), installer or .zip with the app, and a `spectra-dev` .zip with the C++ library; the Python package opens plot windows but does not contain the app. |
| Add-ons (PX4, ROS2), Qt embed | Preview | Separate packages or build options; see [Add-ons and integrations](#add-ons-and-integrations-preview). |
| WebGPU / WebAssembly | Preview | 2D only. |

Every platform needs a working Vulkan 1.2 driver (Mesa, NVIDIA, AMD, Intel, or MoltenVK on
macOS).

### Linux and macOS: one line

```bash
curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh
```

This installs the desktop app, and run again it updates it:

- **Ubuntu 22.04 / 24.04 / 26.04**: the package from the [APT repository](#apt-repository-ubuntu-2204--2404--2604),
  with `sudo`. Updates then come with `apt upgrade`.
- **Other x86_64 Linux** with glibc 2.35 or newer (Debian 12, Fedora 36, Arch): into `~/.local`, without `sudo`.
- **macOS 15 or newer on Apple Silicon**: into `~/.local`. The libraries it needs come from
  [Homebrew](https://brew.sh), which must be there.

Options go after `sh -s --`: `--user` (no `sudo` on Ubuntu either), `--prefix DIR`, `--version X`, `--uninstall`:

```bash
curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh -s -- --uninstall
```

To read the script first: [`packaging/install.sh`](https://github.com/danlil240/Spectra/blob/main/packaging/install.sh).

### Windows: one line

In PowerShell:

```powershell
irm https://danlil240.github.io/Spectra/install.ps1 | iex
```

This installs the desktop app for your user, without administrator rights, and run again it updates it. The app goes into
`%LOCALAPPDATA%\Programs\Spectra`, the Start menu and your `PATH`. To remove it, use **Settings > Apps**, or:

```powershell
& ([scriptblock]::Create((irm https://danlil240.github.io/Spectra/install.ps1))) -Uninstall
```

The other options go in the same place: `-InstallDir DIR`, `-Version X`. Spectra needs a graphics driver with Vulkan and
Microsoft's Visual C++ runtime; if one is missing, the script says how to get it.

To read the script first: [`packaging/install.ps1`](https://github.com/danlil240/Spectra/blob/main/packaging/install.ps1).

### Python

```bash
pip install spectra-plot
spectra --version
spectra
```

The wheel includes the Python API and the desktop app. Run `spectra` from the
same Python environment to launch the app, or `spectra --help` for launch options.
It does not include the ROS 2 add-on: see [Spectra ROS with pip](https://danlil240.github.io/Spectra/ros2-adapter.html#install-pip).

No compiler or Vulkan SDK needed — only a Vulkan-capable driver.

On Windows the package does not contain the app, so there is no `spectra` command: install
the app [with one line](#windows-one-line) or with the installer from the
[releases](https://github.com/danlil240/Spectra/releases).

### APT repository (Ubuntu 22.04 / 24.04 / 26.04)

```bash
# 1. Import the signing key
curl -fsSL https://danlil240.github.io/Spectra/apt/spectra-archive-keyring.asc \
  | sudo gpg --dearmor -o /etc/apt/keyrings/spectra.gpg

# 2. Add the repository (detects your Ubuntu codename)
echo "deb [signed-by=/etc/apt/keyrings/spectra.gpg] https://danlil240.github.io/Spectra/apt $(lsb_release -cs) main" \
  | sudo tee /etc/apt/sources.list.d/spectra.list

# 3. Install
sudo apt update
sudo apt install spectra       # the programs
sudo apt install spectra-dev   # also the C++ library, for programs of your own
```

Each [GitHub release](https://github.com/danlil240/Spectra/releases) also ships `.deb`, `.rpm`,
AppImage, macOS and Windows packages, all GPG-signed.

### Skill for AI agents

Teach Claude Code, Cursor, Codex and other coding agents to plot with Spectra and to drive the app:

```bash
npx skills add danlil240/Spectra
```

The skill is in [`skills/spectra`](https://github.com/danlil240/Spectra/tree/main/skills/spectra).

### Build from source

```bash
sudo apt install build-essential cmake ninja-build git pkg-config \
    libvulkan-dev vulkan-validationlayers mesa-vulkan-drivers \
    glslang-tools \
    libwayland-dev libxrandr-dev libxinerama-dev libxcursor-dev \
    libxi-dev libxkbcommon-dev libgl1-mesa-dev libzstd-dev liblz4-dev \
    python3 python3-pillow libeigen3-dev

git clone https://github.com/danlil240/Spectra.git
cd Spectra
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSPECTRA_USE_ROS2=OFF
cmake --build build -j$(nproc)
./build/examples/basic_line
```

GLFW, Dear ImGui and FlatBuffers are downloaded automatically by CMake. The full list of
packages and CMake options, including the optional ROS2, PX4, Qt, WebGPU, Eigen and FFmpeg
integrations, is in [`BUILD_ENVIRONMENT.md`](https://github.com/danlil240/Spectra/blob/main/BUILD_ENVIRONMENT.md) and the
[Getting Started guide](https://danlil240.github.io/Spectra/getting-started.html).

To use Spectra from your own CMake project after `cmake --install build` or `sudo apt install spectra-dev`
(Windows: unpack `spectra-dev-<version>-win64.zip` and pass its folder as `-DCMAKE_PREFIX_PATH`):

```cmake
find_package(spectra REQUIRED)
target_link_libraries(my_app PRIVATE spectra::spectra)
```

---

## Features

| Area | What you get |
|---|---|
| **Core rendering** | Vulkan pipeline, MSAA, GPU text, SDF anti-aliasing, 19 marker shapes, MATLAB-style format strings (`"r--o"`), mathtext (`$\alpha_1$`) in labels |
| **2D plots** | Lines, scatter, step, error bars, bands, second y axis (`twinx`), log and date-time axes, `imshow`, labelled heatmaps, `contour` / `contourf`, colorbars |
| **Statistics** | Histograms, box plots, violins, bars (grouped, stacked, horizontal), stems |
| **3D** | Surface, mesh, scatter and line plots with lighting, transparency, wireframe, colormaps, depth cues, view cube and ortho/perspective camera |
| **Easy API** | `plot()`, `scatter()`, `subplot()`, `plot3()`, `surf()` and friends in one header, `spectra/easy.hpp` |
| **Python** | One-liners, a `spectra.pyplot` module for matplotlib-style code, `savefig()`, `record()` for videos, pandas DataFrames and Series, NumPy fast path, inline plots and a live canvas in Jupyter |
| **Rust** | The `spectra-plot` crate: the same figures, series, streaming, topics and export as the Python client, in pure Rust |
| **Live data** | Cheap appends, frame callbacks, named topics from any process, UDP JSON/CSV bridge, knobs (sliders your code reads) |
| **Files and layouts** | CSV, Excel, NumPy, MATLAB, PX4 ULog and MCAP (JSON and ROS 2 CDR, no ROS install needed) by drag and drop; layout files that save a dashboard without its data |
| **UI** | Command palette, undo/redo, docking and split views, inspector, data sidebar, configurable shortcuts, style presets, colour-blind palettes |
| **Data interaction** | Tooltips, crosshair, markers, linked axes, shared cursor, compare at x, data transforms |
| **Animation** | Frame callbacks, timeline with scrubbing and loop modes |
| **Export** | Headless PNG/SVG/PDF/GIF/MP4 with an export dialog (size, DPI, theme), plugin API, CMake `find_package` |
| **Add-ons and integrations** (preview) | Spectra ROS (topic monitor, bag player, TF tree) and Spectra PX4 (ULog, live MAVLink) as separate add-ons, Qt6 widgets and PyQt/PySide, WebGPU (2D) |

> **Full breakdown →** [Feature Guide](https://danlil240.github.io/Spectra/features.html) · **The desktop app →** [Using the App](https://github.com/danlil240/Spectra/blob/main/docs/using_the_app.md)

---

## Live topics

Any process can publish named data streams ("topics") to Spectra from C++ or Python, before or
after the UI is open; you then drag a topic onto an axes to plot it live. See the
[Topics guide](https://github.com/danlil240/Spectra/blob/main/docs/topics.md), including a Docker publisher-first workflow.

---

## Examples

More than 50 C++ examples, 18 Python scripts and a Jupyter notebook, and 6 Rust examples cover
everything from a basic line plot to lit 3D surfaces, heatmaps, live streams, multi-window tabs
and headless export.

```bash
./build/examples/basic_line
./build/examples/next_level_scientific
./build/examples/lit_surface_demo
```

> **Index →** [C++ examples](https://github.com/danlil240/Spectra/blob/main/examples/README.md) · [Python examples](https://github.com/danlil240/Spectra/blob/main/python/examples/README.md) ·
> [Rust examples](https://github.com/danlil240/Spectra/blob/main/rust/README.md#examples) ·
> [Examples page](https://danlil240.github.io/Spectra/examples.html)

---

## Add-ons and integrations (preview)

Spectra itself is a general plotting library. Tools for specific fields come as add-ons, each with
its own package, so you only install what you use:

- **Spectra PX4** — `spectra-px4` for PX4 ULog flight logs and live MAVLink telemetry.
  Install it next to Spectra, in the same version: `sudo apt install spectra-px4` on Ubuntu (with the APT repo
  above), or `spectra-px4-<version>-win64.exe` for Windows and the `spectra-px4` archive for macOS from the
  [releases](https://github.com/danlil240/Spectra/releases/latest). `spectra-px4` then starts Spectra with the PX4
  tools. Spectra itself has none of them until you open **View > Panels > Plugins**, check **PX4** and restart it
  ([PX4 docs](https://danlil240.github.io/Spectra/px4-adapter.html)).
- **Spectra ROS** — live ROS 2 topic plotting, bag playback and recording, TF tree and node
  graph, on Linux. `spectra-ros` starts Spectra with them; Spectra itself has none of them until you check
  **ROS 2** in **View > Panels > Plugins** and restart it with ROS 2 sourced. From
  Spectra 0.8.0 on, `sudo apt install spectra-ros` installs it for ROS 2 Jazzy on Ubuntu 24.04, and
  from Spectra 0.9.2 on also for ROS 2 Lyrical on Ubuntu 26.04 (with the APT repo above and
  the ROS 2 package source); otherwise build it with `-DSPECTRA_USE_ROS2=ON`. The pip
  package does not contain it, but both can be installed side by side. See the
  [install steps](https://danlil240.github.io/Spectra/ros2-adapter.html#install) and the
  [ROS 2 docs](https://danlil240.github.io/Spectra/ros2-adapter.html).

Other integrations, enabled at build time:

- **Qt** — a Spectra canvas inside Qt6 widgets from C++, PyQt or PySide
  ([Qt embedding](https://danlil240.github.io/Spectra/qt-embed.html)).
- **WebGPU** — the same 2D C++ code built for the browser with Emscripten, or natively with
  Dawn. 3D is not ported yet ([WebGPU backend](https://danlil240.github.io/Spectra/webgpu.html)).

---

## How it runs: in-process and multi-process

A Spectra program can run in two ways, and both are always compiled in:

- **In-process** (default) — your program owns the window; plot state, UI and the Vulkan
  renderer live in one process.
- **Multi-process** — a `spectra-backend` daemon owns the session and `spectra-window`
  processes draw the windows, connected over a versioned IPC protocol. The Python package and
  topic publishers use this mode, and start the backend automatically when needed. In Python,
  `Session(transport="local")` or `SPECTRA_TRANSPORT=local` draws in the calling process instead:
  no backend and no windows, for scripts that only save figures or show them in a notebook.

At runtime an app uses multi-process mode only when it is given a backend socket (the
`SPECTRA_SOCKET` environment variable or `AppConfig::socket_path`); otherwise it runs
in-process. The CMake option `SPECTRA_RUNTIME_MODE` (`multiproc` by default, or `inproc`) only
decides which binaries are built: `multiproc` also builds `spectra-backend` and
`spectra-window`.

> **Details →** [Architecture overview](https://danlil240.github.io/Spectra/architecture.html)

---

## Quality

- **Nearly 7,000 unit tests** (Google Test), **50+ golden-image tests** rendered headlessly on
  lavapipe, and benchmark suites.
- CI on Linux (GCC and Clang), macOS (Apple Silicon) and Windows (MSVC), plus AddressSanitizer
  and UndefinedBehaviorSanitizer jobs.
- Release pipeline producing `.deb`, `.rpm`, AppImage, macOS and Windows packages and Python
  wheels, all GPG-signed.

```bash
cmake -B build -G Ninja -DSPECTRA_BUILD_TESTS=ON -DSPECTRA_USE_ROS2=OFF
cmake --build build
ctest --test-dir build -LE gpu --output-on-failure
```

---

## Contributing

Contributions are welcome. Please read [CONTRIBUTING.md](https://github.com/danlil240/Spectra/blob/main/CONTRIBUTING.md) for how to build, run
the tests (including GPU tests on lavapipe), format code and write commit messages, and follow the
[Code of Conduct](https://github.com/danlil240/Spectra/blob/main/CODE_OF_CONDUCT.md). Report security issues privately as described in
[SECURITY.md](https://github.com/danlil240/Spectra/blob/main/SECURITY.md).

If you use Spectra in research, see [CITATION.cff](https://github.com/danlil240/Spectra/blob/main/CITATION.cff).

## License

MIT License. See [LICENSE](https://github.com/danlil240/Spectra/blob/main/LICENSE) for details.
