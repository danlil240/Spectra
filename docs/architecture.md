# Spectra Architecture

This document names the **cross-module contracts** that tie Spectra's subsystems together, with the symbol and file each one lives in.

> **Visual maps:** Full-size diagrams in [`diagrams.html`](diagrams.html).

![Spectra data model hierarchy](images/diagrams/data-model.png)

## Core data model (C++)

Hierarchy: **App → Figure → Axes / Axes3D → Series**.

| Symbol | Location | Role |
|--------|----------|------|
| `App` | `src/app/` | Top-level owner; holds managers (no globals). |
| `Figure` | `src/core/figure.*` | Plot container; title, legend, axes list. |
| `Axes` | `src/core/axes.*` | 2D plot area; limits, ticks, series children. |
| `Axes3D` | `src/core/axes3d/` | 3D plot area; camera, grid, 3D series. |
| `Series` | `src/core/series.*` | Line, scatter, bar, heatmap, etc. |
| `Series3D` | `src/core/series3d.*` | Mesh, surface, point cloud. |

Public headers live in `include/spectra/` only. Implementation in `src/core/`.

## Render pipeline

![Render pipeline: Figure state to VulkanBackend](images/diagrams/render-pipeline.png)

| Symbol | Location | Role |
|--------|----------|------|
| `Backend` | `include/spectra/backend.hpp` | Strategy interface for GPU backends. |
| `VulkanBackend` | `src/render/vulkan/vk_backend.*` | Production renderer (Vulkan 1.2+). |
| `WebGPUBackend` | `src/render/webgpu/wgpu_backend.*` | Experimental 2D WebGPU backend. |
| `Renderer` | `src/render/renderer.*` | Queues draw commands; uses active `Backend`. |
| `RenderUpload` | `src/render/render_upload.*` | CPU→GPU upload path for series data. |

**Flow:** `Figure` state changes → `Renderer` builds draw list → `VulkanBackend` records Vulkan commands → shaders in `src/gpu/shaders/` (SPIR-V via CMake).

**Series modules:** a 2D series type lists what it draws (fills, polylines, markers, an image) in one file, `src/draw/series/<type>.cpp`, registered in `src/draw/series_module.cpp`. The `Renderer` draws the list from GPU buffers, and the SVG/PDF export (`src/io/vector_scene.cpp`) from the same geometry on the CPU. How many of a line's points are drawn (view, steps, points per pixel) stays with each output. Plugin series bring their own draw and export callbacks. A 3D series type does the same in `src/draw/series3d/<type>.cpp`, registered in `src/draw/series3d_module.cpp`, with polylines, markers, triangles and edges in data space.

**Around the data:** the grid, border and ticks (`src/draw/axes_frame.*`), the tick labels (`src/draw/axes_labels.*`), the legend (`src/draw/legend.*`) and the colorbar (`src/core/colorbar_layout.hpp`) of 2D axes are laid out once, in figure pixels, for the `Renderer` and the export. The caller passes the width of a text in its own font. The window's legend (`src/ui/overlay/legend_interaction.*`) scrolls and is clickable, so it has its own layout but takes what to show for a series from `legend_swatch()`.

**Around 3D data:** the camera, matrices and back faces of a 3D axes (`src/draw/axes3d_view.*`), its grid, box, tick marks and arrows (`src/draw/axes3d_frame.*`) and its labels (`src/draw/axes3d_labels.*`) are worked out once for the `Renderer` and the export. The `Renderer` leaves hidden parts and lighting to the depth buffer and the shaders; the export has neither, so it projects, lights and clips what the series modules list and sorts it back to front.

**What the renderer takes from the UI:** `src/render` includes no `src/ui` header (`tools/check_layer_includes.py`). Theme colours, data palettes and the rules for auto-coloured series are in `src/draw/plot_colors.*` and `src/draw/data_palette.*`. The `Renderer` reads the active theme through `ui::PlotTheme` (`src/draw/plot_theme.hpp`), which `ThemeManager` implements, and a view's overrides of a series' visibility, colour and opacity through `SeriesLooks` (`src/draw/series_look.hpp`), which `FigureViewModel` implements.

`ImGuiIntegration` holds a pointer to `Backend` for UI overlay rendering and shares the swapchain/render pass with the plot canvas.

## UI layer

| Symbol | Location | Role |
|--------|----------|------|
| `ImGuiIntegration` | `src/ui/imgui/imgui_integration.*` | Main ImGui frame: menubar, canvas, panels, docking. |
| `WindowManager` | `src/ui/window/window_manager.*` | GLFW/SDL window lifecycle, swapchain resize. |
| `InputHandler` | `src/ui/input/input_handler.*` | Mouse/keyboard routing to axes and UI. |
| `SessionRuntime` | `src/ui/app/session_runtime.*` | Multiproc session loop; owns window set. |
| `WindowRuntime` | `src/ui/app/window_runtime.*` | Per-window tick: input → UI → render. |
| `WindowUIContextBuilder` | `src/ui/app/window_ui_context_builder.*` | Wires `ImGuiIntegration`, `WindowManager`, `InputHandler`. |
| `FigureManager` | `src/ui/figures/figure_manager.*` | Figure tabs, active figure, registry. |
| `CommandRegistry` | `src/ui/commands/` | Palette commands and keyboard shortcuts. |

**Flow:** `WindowRuntime::update()` → `ImGuiIntegration::build_ui()` → user edits `Figure`/`Axes`/`Series` → render thread draws via `VulkanBackend`.

## IPC and multiprocess runtime

![Multiproc architecture](images/diagrams/multiproc-architecture.png)

Two settings are involved, and they are easy to confuse:

- **Build time** — the CMake option `SPECTRA_RUNTIME_MODE` (`multiproc` by default, or `inproc`) only
  decides which binaries are built. `multiproc` additionally builds `spectra-backend` and `spectra-window`.
- **Run time** — every `App` runs **in-process** (UI, plot state and renderer in one process) unless a
  backend socket is given via `AppConfig::socket_path` or the `SPECTRA_SOCKET` environment variable;
  then it runs in **multiproc** mode and talks to `spectra-backend` over IPC. Both code paths are always
  compiled (see `App::run()` in `src/ui/app/app.cpp`). The Python client uses the multiproc path
  and auto-launches the backend, except with `Session(transport="local")` or `SPECTRA_TRANSPORT=local`:
  then `daemon::LocalClient` (in `libspectra_embed`) answers the same requests, with the same handlers,
  in the Python process. It has no windows and no topics.
- **Sockets** — `src/ipc/transport.cpp` uses Unix domain sockets on every platform, Windows included.
  They are in `$XDG_RUNTIME_DIR` or the temp directory; on Windows in `%TEMP%\spectra`. Only the
  account that runs the server can connect.

![Python IPC sequence](images/diagrams/python-ipc-sequence.png)

| Binary | Role |
|--------|------|
| `spectra-backend` | `src/daemon/` — owns session graph, routes IPC. |
| `spectra-window` | `src/agent/` — window process; Vulkan + ImGui. |
| Python client | `python/spectra/` — `plot()`, `show()`, session API. |

| Symbol | Location | Role |
|--------|----------|------|
| `PayloadEncoder` | `src/ipc/codec.*` | C++ side: Python/app → backend messages. |
| `PayloadDecoder` | `src/ipc/codec.*` | C++ side: decode incoming payloads. |
| `PayloadEncoder` (Python) | `python/spectra/_codec.py` | Must stay in sync with C++ codec. |
| `PayloadDecoder` (Python) | `python/spectra/_codec.py` | Mirror of C++ decode. |
| `Session` | `python/spectra/_session.py` | Python session handle; transport connect. |
| `Transport` | `python/spectra/_transport.py` | Socket/pipe to `spectra-backend`. |
| FlatBuffers | `src/ipc/schemas/` | Binary schema for high-throughput messages. |

**Cross-language contract:** `tests/unit/test_cross_codec.cpp` and `python/tests/test_codec.py` verify C++ ↔ Python parity. Any IPC change must update both codecs and cross-codec tests.

**Rationale:** Static AST cannot link Python references to C++ `PayloadEncoder` — this document and tests define that bridge.

## Python bindings

| Module | Role |
|--------|------|
| `python/spectra/_easy.py` | MATLAB-style `plot()` API. |
| `python/spectra/_figure.py`, `_axes.py`, `_series.py` | Proxies mirroring C++ hierarchy. |
| `python/spectra/_launcher.py` | Starts backend/window when using `show()`. |

Python **Figure** proxies talk to C++ **Figure** via IPC, not in-process calls (multiproc mode).

## Plugins and workspace

| Symbol | Location | Role |
|--------|----------|------|
| Workspace v3 | `src/ui/workspace/` | Plugin manifests for series, sources, overlays, transforms. |
| Example plugins | `examples/plugins/` | Reference series/overlay/transform plugins. |

Plugins extend **Series** types and UI overlays without modifying core.

## ROS2 and PX4 adapters

| Symbol | Location | Role |
|--------|----------|------|
| ROS 2 plugin | `src/adapters/ros2/plugin/` | ROS menu, panels and plots of the main app; `spectra-ros` only starts it. |
| ROS panels | `src/adapters/ros2/ui/` | Topic, bag, TF, parameter and service panels. |
| ROS message adapters | `src/adapters/ros2/messages/` | Topic → **Series** data path. |
| PX4 / ULog | `src/adapters/px4/` | Add-on of the app: flight-log view and live MAVLink. `spectra-px4` starts the app with it. |

## Automation / MCP

| Symbol | Location | Role |
|--------|----------|------|
| MCP server | `src/ui/automation/` | HTTP MCP for smoke tests, screenshots, plot setup. |

MCP drives a live **Figure** through the same command path as the UI **CommandRegistry**.

Automation is **off by default**. Enable it with `SPECTRA_AUTOMATION=1` (or
`AppConfig::enable_automation`). The MCP server binds `127.0.0.1` and requires a bearer
token on every request (`$SPECTRA_MCP_TOKEN`, or the one in
`$XDG_RUNTIME_DIR/spectra-mcp-<pid>.json`). Screenshot paths are confined to
`$SPECTRA_CAPTURE_DIR`. See [`SECURITY.md`](../SECURITY.md#automation-and-mcp-server).

## Dependency sketch

See the full-size diagrams in [`architecture.html`](architecture.html#visual-overview) and [`diagrams.html`](diagrams.html): data model hierarchy, render pipeline, inproc vs multiproc topology, and Python IPC sequence.
