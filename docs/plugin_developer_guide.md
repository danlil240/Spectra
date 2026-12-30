# Spectra Plugin Developer Guide

> **API version covered**: v2.3 (current stable)  
> **Custom series types** are available since API v2.0 (`series_type_registry`).

---

## Contents

1. [Overview](#overview)
2. [Plugin structure](#plugin-structure)
3. [Build instructions](#build-instructions)
4. [API version negotiation](#api-version-negotiation)
5. [Extension point types](#extension-point-types)
   - [Commands and shortcuts (v1.0)](#commands-and-shortcuts-v10)
   - [Transform plugins (v1.1)](#transform-plugins-v11)
   - [Overlay plugins (v1.2)](#overlay-plugins-v12)
   - [Export format plugins (v1.3)](#export-format-plugins-v13)
   - [Data source plugins (v1.3)](#data-source-plugins-v13)
   - [Panels and menu items (v2.3)](#panels-and-menu-items-v23)
   - [Custom series types (v2.0)](#custom-series-types-v20)
6. [Native plugins (Linux)](#native-plugins-linux)
7. [ABI rules](#abi-rules)
8. [Lifetime and thread safety](#lifetime-and-thread-safety)
9. [Troubleshooting](#troubleshooting)

---

## Overview

![Plugin extension points](images/figma/plugin-extension-points.png)

Full-size version: [diagram gallery](diagrams.html)

Spectra plugins are **shared libraries** (`.so` on Linux, `.dylib` on macOS, `.dll` on Windows) that are discovered and loaded at runtime by `PluginManager`. A plugin exports one mandatory symbol, `spectra_plugin_init`, and an optional `spectra_plugin_shutdown`.

The host calls `spectra_plugin_init` once at load time, passing a `SpectraPluginContext` that provides access to all registries. The plugin fills a `SpectraPluginInfo` struct and registers whatever extension points it needs. No framework inheritance or vtable is required.

All plugin-facing APIs use a **C ABI** (`extern "C"`, no STL types, no exceptions). This ensures binary compatibility across compiler versions and toolchains.

---

## Plugin structure

Every plugin must implement exactly this entry point:

```c
// Required entry point; return 0 on success, non-zero to abort load.
int spectra_plugin_init(const SpectraPluginContext* ctx, SpectraPluginInfo* info_out);
```

And may optionally implement:

```c
// Called by the host when the plugin is unloaded.  Free resources here.
void spectra_plugin_shutdown(void);
```

A minimal skeleton:

```cpp
// my_plugin.cpp
#include <spectra/plugin_api.hpp>

using namespace spectra;

extern "C" {

SPECTRA_PLUGIN_API int spectra_plugin_init(const SpectraPluginContext* ctx, SpectraPluginInfo* info)
{
    info->name              = "My Plugin";
    info->version           = "1.0.0";
    info->author            = "Your Name";
    info->description       = "Short description of what this plugin does";
    info->api_version_major = SPECTRA_PLUGIN_API_VERSION_MAJOR;
    info->api_version_minor = SPECTRA_PLUGIN_API_VERSION_MINOR;

    // Register extension points here, gated by spectra_plugin_api_at_least().

    return 0;
}

SPECTRA_PLUGIN_API void spectra_plugin_shutdown()
{
    // Clean up any resources allocated at init time.
}

} // extern "C"
```

The strings in `SpectraPluginInfo` must remain valid for the lifetime of the plugin (use string literals or `static` storage).

---

## Build instructions

A plugin is a shared library that includes one header, `<spectra/plugin_api.hpp>`. It is installed with Spectra (`include/spectra/` in the source tree), holds plain C types only and needs no other Spectra header.

On Linux the plugin does not link Spectra: the `spectra` program that loads it has the functions of the header. On macOS and Windows the plugin links the `spectra` static library to get them.

### Using the project's CMake helper

The `examples/plugins/CMakeLists.txt` file defines a helper function that sets all required properties:

```cmake
function(add_spectra_plugin name)
    add_library(${name} SHARED ${name}.cpp)
    target_include_directories(${name} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
    )
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_link_libraries(${name} PRIVATE spectra)
    set_target_properties(${name} PROPERTIES PREFIX "")
endfunction()

add_spectra_plugin(my_plugin)
```

Running `cmake --build build --target my_plugin` produces `my_plugin.so` (no `lib` prefix).

### Building outside the Spectra tree

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_plugin CXX)

find_package(spectra REQUIRED)

add_library(my_plugin SHARED my_plugin.cpp)
set_target_properties(my_plugin PROPERTIES PREFIX "")
target_compile_features(my_plugin PRIVATE cxx_std_20)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_include_directories(my_plugin PRIVATE
        $<TARGET_PROPERTY:spectra::spectra,INTERFACE_INCLUDE_DIRECTORIES>)
else()
    target_link_libraries(my_plugin PRIVATE spectra::spectra)
endif()
```

Configure it with `-DCMAKE_PREFIX_PATH=<prefix>` when Spectra is not installed in a system folder.

Or with a raw compiler command on Linux:

```bash
g++ -shared -fPIC -std=c++20 -I<prefix>/include -o my_plugin.so my_plugin.cpp
```

Without an installed Spectra (a wheel from pip has no headers), use the `include` folder of the source tree of the same release: `-I/path/to/spectra/include`.

### Plugin discovery

Place the built `.so` in one of:
- `<config dir>/plugins/` — loaded automatically on startup (`~/.config/spectra/plugins/` by
  default; `$SPECTRA_CONFIG_DIR/plugins/` or `$XDG_CONFIG_HOME/spectra/plugins/` when set)
- A folder added under **View → Plugins → Custom scan directories** — loaded on startup too
- Loaded manually via **View → Plugins → Load Plugin...**

A plugin whose **Enabled** box is unticked is left out at the next start. `spectra --no-plugins`
starts without all of them, for a plugin that causes trouble. The windows that a Python script or a
running backend opens (`spectra-window`) load no plugins.

### Plugin manifests (`plugin.json`)

Each plugin may ship an optional `plugin.json` manifest alongside the shared library. The host reads it at load time and uses the `name`, `version`, and `api_version` fields for display and compatibility checks before calling `spectra_plugin_init`.

Manifest format:

```json
{
  "name": "My Plugin",
  "version": "1.0.0",
  "api_version": "2.0",
  "author": "Your Name",
  "description": "Short description",
  "capabilities": ["overlay", "transform"],
  "dependencies": [],
  "min_spectra_version": "0.5.1"
}
```

`min_spectra_version` is a hint for the user: an older Spectra loads the plugin all the same, and the log and the Plugins panel say that parts of it may not work. API v2.3 came with Spectra 0.5.1.

`capabilities` is informational — it lists the extension point types the plugin registers. Valid values: `"command"`, `"transform"`, `"overlay"`, `"export_format"`, `"data_source"`, `"custom_series"`.

The manifest filename must match the library name: `libmy_plugin.so` → `my_plugin.plugin.json` placed in the same directory (or named `plugin.json` for single-plugin install directories).

---

## API version negotiation

The context struct grows with each version bump. Fields added in later versions are `nullptr` for plugins built against an older version. **Gate registration calls on the `(major, minor)` version pair with `spectra_plugin_api_at_least()`, and null-check the registry** to avoid dereferencing a null registry. Do not test `api_version_minor` on its own: the minor number restarts at 0 on each major bump, so `ctx->api_version_minor >= 1` is false on a v2.0 host even though v2.0 provides every v1.x registry.

```cpp
info->api_version_major = SPECTRA_PLUGIN_API_VERSION_MAJOR;
info->api_version_minor = SPECTRA_PLUGIN_API_VERSION_MINOR;

// v1.1+ required for transform registry
if (spectra_plugin_api_at_least(ctx, 1, 1) && ctx->transform_registry)
    spectra_register_xy_transform(ctx->transform_registry, ...);

// v1.2+ required for overlay registry
if (spectra_plugin_api_at_least(ctx, 1, 2) && ctx->overlay_registry)
    spectra_register_overlay(ctx->overlay_registry, ...);

// v1.3+ required for export format + data source registries
if (spectra_plugin_api_at_least(ctx, 1, 3) && ctx->export_format_registry)
    spectra_register_export_format(ctx->export_format_registry, ...);
```

A v1.0 plugin that requests only commands and shortcuts loads successfully even on a v1.3 host. The host logs a warning if the plugin requests an unsupported minor version.

**Major version increments are breaking.** A v1.x plugin will not load against a v2.x host, and vice versa, unless the host explicitly provides a compatibility shim.

### Version constants

| Constant | Value | Milestone |
|---|---|---|
| `SPECTRA_PLUGIN_API_VERSION_MAJOR` | 2 | Custom series types (`SpectraPluginContext` layout change) |
| `SPECTRA_PLUGIN_API_VERSION_MINOR` | 3 | v2.1: overlay appearance fields (theme, UI scale, font size, text measuring); v2.2: vector (SVG) export of custom series; v2.3: panels and menu items |

v1.1 added the transform registry, v1.2 overlays, v1.3 data sources and export formats;
a v2.x host provides all of them (check with `spectra_plugin_api_at_least()`).

---

## Extension point types

### Commands and shortcuts (v1.0)

Register named commands that appear in the command palette and can be bound to keyboard shortcuts.

```cpp
static void my_command(void* /*user_data*/)
{
    // Runs on the app thread.
}

// In spectra_plugin_init:
SpectraCommandDesc desc{};
desc.id           = "my_plugin.do_thing";  // must be globally unique
desc.label        = "My Plugin: Do Thing";
desc.category     = "My Plugin";
desc.shortcut_hint = "Ctrl+Shift+Y";
desc.callback     = my_command;
desc.user_data    = nullptr;

spectra_register_command(ctx->command_registry, &desc);

// Bind a shortcut (optional)
spectra_bind_shortcut(ctx->shortcut_manager, "Ctrl+Shift+Y", "my_plugin.do_thing");
```

`spectra_bind_shortcut()` returns `-3` and changes nothing when the shortcut belongs to something else, such as `Ctrl+Shift+T`, the Topics panel. The Plugins panel says so, and the user can choose another one in **Settings → Shortcuts**.

Push undo/redo actions for reversible operations:

```cpp
spectra_push_undo(ctx->undo_manager,
                  "My Reversible Action",
                  undo_callback, undo_data,
                  redo_callback, redo_data);
```

Unregister at shutdown:

```cpp
void spectra_plugin_shutdown()
{
    // ctx is no longer available here; the host unregisters commands
    // automatically when the plugin is unloaded.
}
```

The host automatically unregisters all commands that were registered by a plugin when that plugin is unloaded.

---

### Transform plugins (v1.1)

Transforms appear in the **Transforms** menu and are applied to series data (the selected series, else the visible series of the current plot; as a new copy named `<series> · <transform>` in the same plot, or, with *Put Result In*, in a new subplot or in place of the source; undoable). Two signatures are supported.

**Scalar transform** — applied independently to each Y value. X is unchanged:

```cpp
// Callback signature: float f(float value, void* user_data)
static float clamp_transform(float value, void* user_data)
{
    float limit = *static_cast<float*>(user_data);
    return value > limit ? limit : (value < -limit ? -limit : value);
}

static float g_limit = 1.0f;

// In spectra_plugin_init (requires API v1.1+):
spectra_register_transform(ctx->transform_registry,
                            "Clamp ±1",
                            clamp_transform,
                            &g_limit,
                            "Clamp Y values to [-1, +1]");
```

**XY transform** — can modify both axes and reduce the point count (e.g. decimation):

```cpp
// Callback signature:
//   void f(x_in, y_in, count, x_out, y_out, out_count, user_data)
//
// x_out / y_out have room for `count` values: never write more.
// Write the actual output length into *out_count (it starts as `count`).
static void derivative_xy(const float* x_in, const float* y_in,
                           size_t count,
                           float* x_out, float* y_out, size_t* out_count,
                           void* /*user_data*/)
{
    if (count < 2) { *out_count = 0; return; }

    *out_count = count - 1;
    for (size_t i = 0; i < count - 1; ++i)
    {
        x_out[i] = (x_in[i] + x_in[i + 1]) * 0.5f;
        float dx = x_in[i + 1] - x_in[i];
        y_out[i] = (dx != 0.0f) ? (y_in[i + 1] - y_in[i]) / dx : 0.0f;
    }
}

// In spectra_plugin_init (requires API v1.1+):
spectra_register_xy_transform(ctx->transform_registry,
                               "Derivative",
                               derivative_xy,
                               nullptr,
                               "Numerical derivative dy/dx");
```

See `examples/plugins/transform_smooth.cpp` for a complete moving-average example.

---

### Overlay plugins (v1.2)

Overlays are drawn on top of every axes viewport via `ImDrawList`. The host calls each registered overlay callback after the axes canvas is painted.

```cpp
static void my_overlay(const SpectraOverlayContext* ctx, void* /*user_data*/)
{
    if (!ctx || !ctx->is_hovered)
        return;

    // Draw a diagonal line across the viewport.
    spectra_overlay_draw_line(ctx,
        ctx->viewport_x,              ctx->viewport_y,
        ctx->viewport_x + ctx->viewport_w, ctx->viewport_y + ctx->viewport_h,
        SPECTRA_OVERLAY_COLOR(255, 0, 0, 255),   // opaque red (== 0xFF0000FF)
        1.5f);

    // Print series count in the top-left corner.
    char buf[32];
    snprintf(buf, sizeof(buf), "series: %d", ctx->series_count);
    spectra_overlay_draw_text(ctx,
        ctx->viewport_x + 4.0f, ctx->viewport_y + 4.0f,
        buf,
        SPECTRA_OVERLAY_COLOR(255, 255, 255, 255));  // opaque white
}

// In spectra_plugin_init (requires API v1.2+):
spectra_register_overlay(ctx->overlay_registry, "My Overlay", my_overlay, nullptr);
```

**SpectraOverlayContext fields:**

| Field | Type | Description |
|---|---|---|
| `viewport_x/y` | `float` | Top-left corner of the axes canvas in window coordinates |
| `viewport_w/h` | `float` | Width and height of the axes canvas |
| `mouse_x/y` | `float` | Current mouse position in window coordinates |
| `is_hovered` | `int` (bool) | Non-zero when the mouse is inside the viewport |
| `figure_id` | `uint32_t` | ID of the parent figure |
| `axes_index` | `int` | Index of this axes within the figure |
| `series_count` | `int` | Number of series on this axes |

**Appearance fields (API v2.1+)** — appended to the end of the struct. Read them only when the
host reported v2.1 or newer to `spectra_plugin_init` (`major > 2`, or `major == 2 && minor >= 1`);
older hosts pass a shorter struct.

| Field | Type | Description |
|---|---|---|
| `struct_size` | `uint32_t` | `sizeof(SpectraOverlayContext)` as filled by the host |
| `flags` | `uint32_t` | `SPECTRA_OVERLAY_FLAG_HAS_THEME` when `theme` is valid |
| `ui_scale` | `float` | UI scale factor (1.0 = 100%); multiply thicknesses, radii, gaps |
| `font_size` | `float` | Current UI font height in pixels (already scaled) |
| `theme` | `SpectraOverlayTheme` | Packed host theme colours: `canvas_bg`, `crosshair`, `text`, `text_secondary`, `label_bg`, `label_border`, `accent`, `axis_line`, `grid_major` |
| `measure_text` | function pointer | Measures text in the host UI font (may be `NULL`) |

Use `spectra_overlay_place_label()` to keep a label beside the cursor but inside the viewport.

**Drawing helpers** — do not link ImGui directly; use these host-provided wrappers:

| Function | Description |
|---|---|
| `spectra_overlay_draw_line` | Line between two points |
| `spectra_overlay_draw_rect` | Outlined rectangle |
| `spectra_overlay_draw_rect_filled` | Filled rectangle |
| `spectra_overlay_draw_text` | Text at a position |
| `spectra_overlay_draw_circle` | Outlined circle |
| `spectra_overlay_draw_circle_filled` | Filled circle |

All colors are packed `uint32_t` values with **red in the low byte** (ImGui's `IM_COL32`
layout), so a hex literal reads `0xAABBGGRR`: opaque yellow is `0xFF00FFFF`, and
`0xFFFFFF00` is opaque cyan. Build colours with `SPECTRA_OVERLAY_COLOR(r, g, b, a)` /
`spectra_overlay_pack_rgba()`, and prefer `ctx->theme` colours (v2.1+) so overlays stay
visible on light and dark themes.

Unregister explicitly if needed:

```cpp
spectra_unregister_overlay(ctx->overlay_registry, "My Overlay");
```

The host unregisters all overlays automatically when the plugin is unloaded.

See `examples/plugins/overlay_crosshair.cpp` for a complete crosshair example.

---

### Export format plugins (v1.3)

Register a custom file format that appears at the end of **File → Export**.

```cpp
static int my_export(const spectra::SpectraExportContext* ctx, void* /*user_data*/)
{
    if (!ctx || !ctx->output_path)
        return 1;

    FILE* f = fopen(ctx->output_path, "wb");
    if (!f) return 1;

    // ctx->figure_json      — JSON description of axes/series/labels/limits
    // ctx->figure_json_len  — byte length of the JSON string
    // ctx->rgba_pixels      — raw RGBA buffer (may be NULL if not rendered)
    // ctx->pixel_width/height

    // ... write to file ...

    fclose(f);
    return 0;   // 0 = success
}

// In spectra_plugin_init (requires API v1.3+):
spectra_register_export_format(ctx->export_format_registry,
                                "My Format",     // display name
                                "myfmt",         // file extension (no dot)
                                my_export,
                                nullptr);
```

**SpectraExportContext fields:**

| Field | Type | Description |
|---|---|---|
| `figure_json` | `const char*` | JSON string describing the figure |
| `figure_json_len` | `size_t` | Byte length of `figure_json` |
| `rgba_pixels` | `const uint8_t*` | Raw RGBA pixel buffer, or `NULL` |
| `pixel_width/height` | `uint32_t` | Pixel buffer dimensions |
| `output_path` | `const char*` | Destination file path |

`figure_json` holds the 2D lines and points. A right y axis is an entry of its own in `axes`,
with the `index` of its subplot and `"right_axis": true`. Spectra tells the user which series
(bars, 3D, ...) are not in it, and whether your callback wrote the file.

Unregister:

```cpp
spectra_unregister_export_format(ctx->export_format_registry, "My Format");
```

See `examples/plugins/export_csv.cpp` for a complete CSV export example.

---

### Data source plugins (v1.3)

Data sources supply streaming data to Spectra's live series. Registered sources appear in the **Data sources** section of the **Topics** panel (Ctrl+Shift+T), where the user can start and stop them. While a source runs, the host calls `poll_fn` once per frame and publishes each point as a sample `(timestamp, value)` on the topic `<source name>/<series_label>` (for example `Sine Generator/sine`); drag the topic onto an axes to plot it. See [Topics](topics.md#plugin-data-sources-as-topics).

```cpp
struct MySourceState
{
    bool running = false;
    double t    = 0.0;
};

static MySourceState g_state;

static void   source_start(void* ud)      { static_cast<MySourceState*>(ud)->running = true; }
static void   source_stop(void* ud)       { static_cast<MySourceState*>(ud)->running = false; }
static int    source_running(void* ud)    { return static_cast<MySourceState*>(ud)->running ? 1 : 0; }

static size_t source_poll(spectra::SpectraDataPoint* out, size_t max, void* ud)
{
    auto* s = static_cast<MySourceState*>(ud);
    if (!s->running || max == 0) return 0;

    s->t += 0.016;  // assume ~60 Hz
    out[0].series_label = "sine";
    out[0].timestamp    = s->t;
    out[0].value        = static_cast<float>(sin(s->t));
    return 1;
}

static void source_ui(void* ud)
{
    // Optional: draw ImGui controls in the Data Sources panel.
    // Do NOT call spectra_overlay_draw_* here — this is a UI callback, not an overlay.
}

// In spectra_plugin_init (requires API v1.3+):
spectra::SpectraDataSourceDesc desc{};
desc.name         = "Sine Generator";
desc.start_fn     = source_start;
desc.stop_fn      = source_stop;
desc.is_running_fn = source_running;
desc.poll_fn      = source_poll;
desc.build_ui_fn  = source_ui;   // optional; set to NULL if not needed
desc.user_data    = &g_state;

spectra_register_data_source(ctx->data_source_registry, &desc);
```

**SpectraDataPoint fields:**

| Field | Type | Description |
|---|---|---|
| `series_label` | `const char*` | Target series name (must remain valid until after poll returns) |
| `timestamp` | `double` | Seconds; epoch is source-defined |
| `value` | `float` | Scalar value for this data point |

**SpectraDataSourceDesc fields:**

| Field | Required | Description |
|---|---|---|
| `name` | Yes | Human-readable source name |
| `name_fn` | No | Dynamic name callback; overrides `name` if non-null |
| `start_fn` | Yes | Called when user starts the source |
| `stop_fn` | Yes | Called when user stops the source |
| `is_running_fn` | Yes | Returns non-zero when running |
| `poll_fn` | Yes | Returns new data points (called once per frame) |
| `build_ui_fn` | No | Optional ImGui panel; set to `NULL` to skip |
| `user_data` | — | Passed to all callbacks |

Unregister:

```cpp
spectra_unregister_data_source(ctx->data_source_registry, "Sine Generator");
```

### Panels and menu items (v2.3)

A plugin can add ImGui panels and menu items to the window it is loaded
into (the window whose commands it registers). When that window closes,
Spectra moves them to another open window; the plugin stays loaded and keeps
its state. Unloading the plugin removes them; disabling it hides its panels and
greys out its menu items. Both appear at the window's next frame.

```cpp
#include <imgui.h>

static void draw_stats(void* user_data, void* imgui_context)
{
    // The plugin may carry its own copy of ImGui: use the host's context.
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(imgui_context));
    ImGui::Text("Samples: %d", *static_cast<int*>(user_data));
}

if (spectra_plugin_api_at_least(ctx, 2, 3) && ctx->panel_registry)
{
    SpectraPanelDesc panel{};
    panel.id              = "myplugin.stats";
    panel.title           = "Stats";
    panel.category        = "My Plugin";        // NULL: "Plugins"
    panel.slot            = SPECTRA_DOCK_RIGHT;  // where it docks the first time
    panel.default_visible = 1;
    panel.imgui_version   = IMGUI_VERSION_NUM;   // must match the host's ImGui
    panel.draw            = draw_stats;
    panel.user_data       = &g_samples;
    spectra_register_panel(ctx->panel_registry, &panel);

    // "Menu/Item" or "Menu/Submenu/Item"; the command must be registered first.
    spectra_register_menu_item(ctx->menu_registry, "Tools/Stats/Reset", "myplugin.reset");
}
```

The host calls `ImGui::Begin(title)` and `ImGui::End()` around `draw`; draw
only the contents. Dock slots are `SPECTRA_DOCK_FLOATING`, `_LEFT`, `_RIGHT`
and `_BOTTOM`; once the user moves the panel, their layout wins. The user can also
drag the panel out of the Spectra window; it is still drawn in the same ImGui
context, so `draw` needs nothing special for that.

Both functions return `0` on success, `-1` for a bad argument (a null or empty
id, title or draw function, an unknown slot, a menu path that is not
`Menu/Item` or `Menu/Submenu/Item`), `-2` when `imgui_version` is not the
host's `IMGUI_VERSION_NUM`, `-3` for an id or menu path already in use, and
`-4` for a command that is not registered.

See `examples/plugins/panel_hello.cpp` for a complete example.

### Custom series types (v2.0)

A plugin can add a plot type with shaders of its own. It registers a name, the SPIR-V code of a vertex and a fragment shader, and four callbacks:

```cpp
struct MyState { SpectraBufferHandle buffer; uint32_t count; };

// Called when the data changed.  `slot` points to a void* that belongs to the series.
static int my_upload(SpectraBackendHandle backend, const void* data, void* slot, size_t count, void*)
{
    auto** state = static_cast<MyState**>(slot);
    const size_t bytes = count * sizeof(float);
    if (*state)
        spectra_backend_destroy_buffer(backend, (*state)->buffer);
    else
        *state = new MyState{};
    (*state)->buffer = spectra_backend_create_buffer(backend, SPECTRA_BUFFER_USAGE_STORAGE, bytes);
    (*state)->count  = static_cast<uint32_t>(count);
    spectra_backend_upload_buffer(backend, (*state)->buffer, data, bytes, 0);
    return 0;
}

// Called for each visible series and frame.
static int my_draw(SpectraBackendHandle backend, SpectraPipelineHandle pipeline, const void* slot,
                   const SpectraViewport*, const SpectraSeriesPushConst* constants, void*)
{
    const MyState* state = *static_cast<MyState* const*>(slot);
    spectra_backend_bind_pipeline(backend, pipeline);
    spectra_backend_bind_buffer(backend, state->buffer, 0);
    spectra_backend_push_constants(backend, constants);
    spectra_backend_draw_instanced(backend, 6, state->count, 0, 0);   // a quad for each value
    return 0;
}

// What the axes show when they fit the data.
static int my_bounds(const void* data, size_t count, SpectraRect* out, void*);

// Called when the series is removed or the plugin unloads.
static void my_cleanup(SpectraBackendHandle backend, void* slot, void*)
{
    auto** state = static_cast<MyState**>(slot);
    if (*state)
        spectra_backend_destroy_buffer(backend, (*state)->buffer);
    delete *state;
    *state = nullptr;
}

// In spectra_plugin_init (requires API v2.0+):
if (spectra_plugin_api_at_least(ctx, 2, 0) && ctx->series_type_registry)
{
    SpectraSeriesTypeDesc desc{};
    desc.type_name       = "my_type";
    desc.vert_spirv      = my_vert;        // compiled with glslangValidator -V
    desc.vert_spirv_size = sizeof(my_vert);
    desc.frag_spirv      = my_frag;
    desc.frag_spirv_size = sizeof(my_frag);
    desc.topology        = SPECTRA_TOPOLOGY_TRIANGLE_LIST;
    desc.upload_fn       = my_upload;
    desc.draw_fn         = my_draw;
    desc.bounds_fn       = my_bounds;
    desc.cleanup_fn      = my_cleanup;
    spectra_register_series_type(ctx->series_type_registry, &desc);
}
```

A C++ program adds a series of the type with `spectra::CustomSeries("my_type")` (`<spectra/custom_series.hpp>`) and gives it a block of data, which reaches the callbacks as it is. The shaders read the frame constants from set 0, the series constants (`SpectraSeriesPushConst`) as push constants and the buffer from set 1, binding 0. `examples/plugins/series_heatmap.cpp` and `examples/plugins/shaders/` are a complete example, with the compilation of the shaders in `examples/plugins/CMakeLists.txt`.

#### Vector (SVG) export of custom series (v2.2)

SVG exports do not run GPU pipelines, so a custom series type only appears in them when it
registers a CPU export callback after `spectra_register_series_type()`:

```cpp
static int my_export(const void* data, size_t count, const SpectraVectorSink* sink, void*)
{
    const float rgba[4] = {1.0f, 0.0f, 0.0f, sink->opacity};
    sink->fill_rect(sink->host, 0.0f, 0.0f, 1.0f, 1.0f, rgba);   // data coordinates
    return 0;                                                     // non-zero: series dropped
}

if (spectra_plugin_api_at_least(ctx, 2, 2))
    spectra_register_series_vector_export(ctx->series_type_registry, "my_type", my_export, nullptr);
```

The sink offers `fill_polygon`, `stroke_polyline` and `fill_rect`; coordinates are data space
(the host adds the series offset and applies the axes limits and log scales), colours straight
RGBA in [0, 1]. `series_color` is the series colour as drawn and `opacity` the series opacity.
Series whose type has no callback (or whose plugin is disabled) are replaced by an XML comment
and a logged warning. 2D axes only.

---

## Native plugins

A native plugin is a shared library that uses Spectra's C++ code directly
instead of the C ABI above: it links no copy of Spectra and takes what it uses
from the program that loads it. The PX4 add-on (`src/adapters/px4/plugin/`,
Linux, macOS and Windows) and the ROS 2 support of the main app
(`src/adapters/ros2/plugin/`, Linux) are built that way. Native plugins are not
a stable ABI: one loads only into the Spectra build it was compiled with
(`SPECTRA_BUILD_ID`), so it is built in the same tree as the program.

### Building one

```cmake
add_library(my_native_plugin MODULE my_plugin.cpp)
spectra_native_plugin_usage(my_native_plugin)   # Spectra headers, no Spectra library
```

A program that loads native plugins (the app, a test) calls
`spectra_export_host_symbols(<target>)`. It then holds all of Spectra, also what
it does not use itself, and gives it to plugins:

- Linux: through a version script (`cmake/spectra_app_exports.map`). In a normal
  build the code of `spectra` is in `libspectra_runtime.so`, which the program
  links, and that library exports the symbols (`SPECTRA_SHARED_RUNTIME`).
- macOS: a program exports everything. A name that Spectra does not have is an
  error when the plugin is linked.
- Windows: the program exports the functions of Spectra and Dear ImGui, which
  `cmake/native_plugin/windows_exports.cpp` lists from the static libraries. The
  plugin finds them in the program that runs, whatever its name. Data is not
  exported: reach a global or static variable of Spectra through a function.

Third-party code compiled into Spectra (stb, tinyfiledialogs) is not for
plugins; one that needs it compiles its own copy with hidden visibility.

### Manifest

`<name>.plugin.json` next to the library, in `plugins/` next to the executable,
`lib/spectra/plugins` of the install, a directory on `SPECTRA_PLUGIN_PATH`, or
`<config dir>/addons` (`~/.config/spectra/addons`; for an AppImage or an
unpacked archive, searched last). An installer on Windows can register its
folder instead: a value under `Software\spectra-plot\Plugins` in the 32-bit view
of the registry. `SPECTRA_PLUGIN_PATH` is a list separated as in `PATH`:

```json
{
  "name": "ROS 2",
  "kind": "native",
  "library": "libspectra_ros.so",
  "version": "0.5.0",
  "build_id": "<SPECTRA_BUILD_ID>",
  "requires_env": {"ROS_DISTRO": "jazzy"},
  "requires_hint": "ROS 2 jazzy: source /opt/ros/jazzy/setup.bash",
  "env_libraries": {"RMW_IMPLEMENTATION": "lib*.so"},
  "file_extensions": ["db3", "mcap"],
  "opens_directories": true,
  "opt_in": true,
  "description": "ROS 2 topics, TF, 3D scene, bags, parameters and services"
}
```

The library is opened only when `build_id` matches and every `requires_env`
variable has its value; otherwise the Plugins panel shows why it was not
loaded (`requires_hint` says how to set the variables). `env_libraries` lists
variables that name a library which the plugin's own libraries load (`*` is the
value): when one is set and that library is not on `LD_LIBRARY_PATH`
(`DYLD_LIBRARY_PATH` on macOS, `PATH` on Windows), the plugin is not opened
either. A plugin with `opt_in` is off until the user checks it in the Plugins
panel or starts Spectra for it (`--addon NAME`); an add-on for one field should
set it. `file_extensions` and `opens_directories` let the command line accept
those files and folders.

### Entry point and lifetime

```cpp
#include "ui/workspace/native_plugin.hpp"

class MyPlugin final : public spectra::NativePlugin
{
    void attach_window(spectra::WindowHost& window) override;   // add panels, menus, ...
    void detach_window(spectra::WindowHost& window) override;   // remove all of it
    void shutdown() override;
    std::string problem() const override;   // shown in the Plugins panel
};

extern "C" SPECTRA_PLUGIN_API const spectra::SpectraNativePluginEntry*
spectra_native_plugin_entry();   // {SPECTRA_BUILD_ID, create}
```

- `create(NativePluginHost&)` runs once per process. It returns the plugin, or
  the reason it refuses (shown in the Plugins panel). Process-wide things go
  through the host: log readers, data sources, file-open handlers, the config
  directory and `request_redraw()`.
- `attach_window()` runs for every window, including windows opened later.
  Through `WindowHost` a plugin adds panels, menus, commands, shortcuts, Data
  sidebar providers, scene render callbacks, background ticks, per-frame
  updates of the figure on screen, drop targets on the figures and on the
  empty window, and Log Browser file views (`ui/logs/log_file_view.hpp`: a
  richer view of the log files it understands). `detach_window()` removes all
  of it; the GPU is idle then, so GPU objects can be released.
- `WindowHost::add_file_settings()` stores a text of the plugin in the window's
  file (File > Save, layouts, autosave) under the plugin's name. A file opened
  without the plugin keeps the text and says which add-on it belongs to. Leave
  paths, hosts and devices out of what goes into a layout
  (`AddonSettings::Target::Layout`), and call `file_settings_changed()` when the
  user changes one of these settings. Per-user settings belong in `config_dir()`.
- `spectra --addon NAME ARGS...` starts Spectra for one add-on. The plugin reads
  its arguments with `NativePluginHost::launch_args(name)` and can give its
  window an application's face: `set_app_identity()` (window title, no question
  about saving a window that never had a file), `add_status_segment()`,
  `toasts()`, `undo()`, `axis_links()`, and `set_ulog_provider()` for layouts
  with `ulog://` bindings.
- `WindowHost::set_binding_provider("ros", fn)` makes the plugin's series come
  back with a layout: give each one a URI of the plugin's own scheme
  (`Series::set_data_binding("ros://...")`), and `fn` fills the empty series, or
  arranges that it is filled later, when a layout with such a URI is opened.
- `shutdown()` runs after every window is detached. The library stays loaded
  until the process exits.
- Everything runs on the main thread, except `request_redraw()`, which any
  thread may call.
- Exceptions must not leave `create()` or the plugin's methods. Catch them,
  log them and report the first one through `problem()`.
- The user can switch a native plugin off in the Plugins panel: it is detached
  from every window at once and not loaded at the next start. Switched on, it
  is attached to every window again. `attach_window()` may therefore run again
  for a window it was detached from.

### Built-in plugins

A program can also link a native plugin in and register it at start with
`register_builtin_native_plugin(name, create)`
(`ui/workspace/builtin_native_plugins.hpp`). A built-in plugin uses the same
interface and needs no manifest or shared library. The Plugins panel lists it
only when it is registered as `opt_in`. The PX4 add-on is one in Python
wheels, which have no add-on package, and in builds with
`SPECTRA_PX4_PLUGIN_LOADABLE=OFF`; elsewhere the same code is a loaded plugin. A
plugin with the name of a built-in one is not loaded.

`spectra-window` loads only plugins whose manifest has `"window_agent": true`.
`spectra --export`, which has no window, loads only those with `"log_fields": true`
and asks their `log_fields()` for what they compute from a ULog (the PX4 add-on:
roll, pitch and yaw in degrees).
When any other native plugin can be loaded, `spectra` runs in-process instead of
attaching to a running backend. Core Spectra includes no add-on code;
`tools/check_core_addon_free.py` checks that.

---

## ABI rules

### What can cross the plugin boundary

| Allowed | Notes |
|---|---|
| Plain C types (`int`, `float`, `double`, `size_t`, `uint32_t`, …) | Safe across ABI |
| `const char*` (null-terminated) | Lifetime: see below |
| `void*` opaque handles | Dereferenced only by the host |
| Structs composed entirely of the above | No virtual functions, no STL members |
| Function pointers matching the declared typedef | Must use C calling convention |

### What must NOT cross the plugin boundary

| Forbidden | Reason |
|---|---|
| `std::string`, `std::vector`, any STL container | ABI varies by compiler/stdlib |
| C++ exceptions | Exception tables are ABI-specific |
| `new`/`delete` from the host heap | Heap ownership mismatch across module boundaries |
| ImGui types (`ImDrawList*`, `ImVec2`, …) | Not stable; use `spectra_overlay_draw_*` helpers |
| Vulkan handles (`VkDevice`, `VkQueue`, …) | Not exposed; custom series use the `spectra_backend_*` functions |
| References to temporaries | Pointer must outlive the call |

---

## Lifetime and thread safety

### String lifetimes

Strings passed **into** a registration function (names, descriptions, command IDs) must remain valid for the lifetime of the plugin. Use string literals (`"My Name"`) or static storage. Do not pass stack-allocated buffers.

Strings passed **out** of a poll callback (`SpectraDataPoint::series_label`) must remain valid until the callback returns. After `poll_fn` returns the host has consumed the value.

### Callback thread

All callbacks are called from the **app thread** (the same thread that runs the ImGui frame loop). Callbacks must not:
- Block for extended periods
- Spawn threads that call back into the host
- Acquire locks held by the host (deadlock risk)

If a plugin needs to produce data from a background thread, protect shared state with its own mutex and copy data out in `poll_fn`.

### When a callback fails

A callback that throws a C++ exception, or crashes on Linux and macOS, does not take Spectra along: the log and a message in the window name it, and it is switched off. A transform leaves the series as they were and disappears from the menu, an undo step is dropped, a panel stays empty, an overlay or export format is no longer called, a data source stops; a command is switched off after three failures. Disabling and enabling the plugin in the Plugins panel brings a transform or panel back. Do not rely on this: catch your own exceptions.

### Registry access

All host registries are internally mutex-protected. It is safe to call `spectra_register_*` / `spectra_unregister_*` from any thread, but in practice plugins are loaded on the app thread and there is no need to do cross-thread registration.

### Overlay draw callbacks

Overlay callbacks are called inside an active `ImDrawList` scope. No allocations are permitted inside the callback. Pre-allocate all buffers (e.g. for label strings) as static or member storage.

---

## Troubleshooting

### Plugin fails to load

- Check that `spectra_plugin_init` is exported with C linkage (`extern "C"`). Symbol mangling is the most common cause of load failure.
- Verify the shared library was built with the same `SPECTRA_PLUGIN_API_VERSION_MAJOR` as the host. A major mismatch causes an immediate load rejection with a logged error.
- Ensure all transitive dependencies of the plugin `.so` are on `LD_LIBRARY_PATH` (Linux) or `DYLD_LIBRARY_PATH` (macOS).

### Registration call is silently ignored

- Check that you are gating the call with `spectra_plugin_api_at_least(ctx, major, minor)` rather than `api_version_minor` alone. If the guard condition is false the registration is skipped without error.
- Verify the registry pointer in the context is non-null before calling the register function.

### Commands registered by the plugin are not in the palette

- Confirm the `id` field in `SpectraCommandDesc` is unique. A command with the ID of another one replaces it.

### Overlay is not rendered

- Ensure the callback is not returning early due to `!ctx->is_hovered` when you expect it to draw unconditionally.
- Drawing functions outside a valid `SpectraOverlayContext` are no-ops. Do not cache the context pointer across frames.

### Transform does not appear in the menu

- The `name` passed to `spectra_register_transform` must be unique within the registry. A transform with the name of another one replaces it.
- A transform that threw an exception is switched off. The log says why.

### API version mismatch warning in the log

```
Plugin 'Foo' requests API v2.5 but host only supports v2.3. Some features may not be available.
```

The plugin is loaded, but the context has no fields of the newer minor versions. The plugin must check the version before it uses them (`spectra_plugin_api_at_least()`).

### Debug logging

Spectra logs the loading of each plugin and every failure under the category `plugin`. Set the environment variable `SPECTRA_LOG_LEVEL=debug` before running Spectra for more messages in the console.
