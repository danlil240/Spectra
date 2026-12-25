# Spectra inside another program

| The user has | Use |
|---|---|
| A program that only needs pictures (web endpoint, report) | C++ `spectra::render` in [cpp.md](cpp.md#pixels-in-memory), Python `spectra.embed` in [python.md](python.md#images-without-a-backend) |
| A C++ GUI that should show a live, pannable plot | `spectra::EmbedSurface` (below) |
| A Python GUI or a notebook | `sp.EmbedSurface` (below), or the Qt canvas in [python.md](python.md#jupyter-and-qt) |
| A Qt6 program in C++ | The Qt classes: https://danlil240.github.io/Spectra/qt-embed.html. Spectra must be built from source with Qt |
| C, C# or another language with a C interface | The C API (below) |
| A web page | WebGPU, a preview (below) |

An `EmbedSurface` opens no window. It draws into memory; the program shows the pixels and passes the
mouse and keyboard on. Figures and axes on it work as everywhere else.

## C++

The installed `spectra` package has it. Link `spectra::spectra` as usual.

```cpp
#include <spectra/embed.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
    spectra::EmbedConfig config;
    config.width  = 800;
    config.height = 600;
    config.theme  = "light";
    config.show_imgui_chrome = true;         // needed for hover, click and select
    spectra::EmbedSurface surface(config);
    if (!surface.is_valid()) return 1;       // no Vulkan driver

    auto& ax = surface.figure().subplot(1, 1, 1);
    std::vector<float> x(200), y(200);
    for (size_t i = 0; i < x.size(); ++i) { x[i] = i * 0.05f; y[i] = std::sin(x[i]); }
    ax.line(x, y).label("sin");
    ax.xlim(0.0f, 10.0f);
    ax.ylim(-1.2f, 1.2f);

    surface.set_on_hover([](int axes, int series, std::size_t point, double px, double py) {
        if (series >= 0) std::printf("axes %d series %d point %zu: %g, %g\n", axes, series, point, px, py);
    });
    surface.set_on_point_selected([](int, int, std::size_t point, double, double) {
        std::printf("clicked point %zu\n", point);
    });
    surface.set_redraw_callback([] { /* ask the GUI for a repaint */ });

    // In every paint of the GUI:
    std::vector<std::uint8_t> rgba(std::size_t{surface.width()} * surface.height() * 4);
    surface.update(0.016f);                  // seconds since the last paint
    return surface.render_to_buffer(rgba.data()) ? 0 : 1;
}
```

- `show_imgui_chrome` (Python: `imgui_chrome`) also draws the frame and the crosshair of the Spectra app
  round the plot. Leave it off when the plot only has to be shown, panned and zoomed.
- Pass input on with `inject_mouse_move(x, y)`, `inject_mouse_button(button, action, mods, x, y)`,
  `inject_scroll(dx, dy, x, y)`, `inject_key` and `inject_char`. Positions are pixels from the top left.
  The constants are GLFW's, in `spectra::embed`: button 0 left, 1 right, 2 middle; action 1 press, 0
  release; mods 1 Shift, 2 Ctrl, 4 Alt.
- Hover reports the sample nearest to the pointer, however far away it is. It is called when that sample
  changes, and with series -1 when the pointer leaves the plot. To react only near a sample, keep the last
  one and compare it, at every mouse move, with `cursor_data(x, y)`: the data position under the pointer.
- A click must be within about 15 pixels of a sample. Hover and clicks come with the next `update`, and only
  after the first paint.
- `set_on_series_selected(axes, series)` and `set_on_view_changed(xmin, xmax, ymin, ymax)` report the
  other events. `set_frame_callback(time, dt)` runs in every `update`, for live data.
- `resize(w, h)` follows the widget, `set_dpi_scale(2.0f)` suits a HiDPI display.
- After changing data or axes yourself, ask for a repaint yourself: the redraw callback does not
  report that.
- `render_to_image` (sharing a Vulkan image) is not implemented and returns `false`.

## Python

The Linux wheel includes the library it needs (see
[python.md](python.md#images-without-a-backend) for macOS).

```python
import spectra as sp

surface = sp.EmbedSurface(800, 600, imgui_chrome=True)   # needed for hover, click and select
ax = surface.figure().subplot(1, 1, 1)
ax.line([0, 1, 2, 3], [0, 1, 4, 9], label="x^2")

surface.set_on_hover(lambda axes, series, point, x, y: print("over", series, point, x, y))
surface.set_on_point_selected(lambda axes, series, point, x, y: print("clicked", point, x, y))

def paint():                            # call it in every paint of the GUI
    surface.update(0.016)               # seconds since the last paint
    return surface.render()             # RGBA bytes; also render_numpy() and render_png("a.png")

paint()                                 # the first paint places the axes; mouse input counts after it
surface.mouse_move(400, 300)            # from the GUI's own mouse event, in pixels
paint()
pixels = paint()                        # by now "over 0 2 2.0 4.0" is printed
surface.close()
```

`surface.cursor_data()` returns the data position under the pointer, or `None`. The other input calls are
`mouse_button(button, action, mods, x, y)`, `scroll(dx, dy, x, y)`, `key` and `char`, with the numbers from
the C++ list above. `set_on_series_selected`, `set_on_view_changed`, `set_on_frame` and
`set_redraw_callback` work as in C++.

## C and other languages

`<spectra/spectra_embed_c.h>` offers the same surface as plain C functions. They are in the shared
library `libspectra_embed`, which the APT package does not contain: build Spectra from source with
`-DSPECTRA_BUILD_EMBED_SHARED=ON`.

```c
#include <spectra/spectra_embed_c.h>
#include <stdio.h>

int main(void) {
    SpectraEmbed* s = spectra_embed_create(800, 600);
    if (!s) { fprintf(stderr, "%s\n", spectra_last_error()); return 1; }
    SpectraAxes* ax = spectra_figure_subplot(spectra_embed_figure(s), 1, 1, 1);
    float x[] = {0, 1, 2, 3}, y[] = {0, 1, 4, 9};
    spectra_axes_line(ax, x, y, 4, "x^2");
    int ok = spectra_embed_render_png(s, "c.png");      /* or spectra_embed_render(s, rgba) */
    spectra_embed_destroy(s);
    return ok ? 0 : 1;
}
```

For another language: every handle (`SpectraEmbed*`, `SpectraAxes*`, ...) is a plain pointer, sizes and
counts are `uint32_t`, data is `const float*`, text is UTF-8, and a pixel buffer has width x height x 4
bytes. Input goes in through `spectra_embed_mouse_move`, `spectra_embed_mouse_button`,
`spectra_embed_scroll` and `spectra_embed_key`, then `spectra_embed_update(s, seconds)`. All functions are in
https://github.com/danlil240/Spectra/blob/main/include/spectra/spectra_embed_c.h. The library is
`spectra_embed.dll` on Windows and `libspectra_embed.dylib` on macOS.

## In a web page

C++ plot code can run in a browser through WebGPU (Emscripten, Chrome or Edge 113 and newer). It is an
experimental preview, 2D only, and needs a build from source with `-DSPECTRA_USE_WEBGPU=ON`. The steps and
limits are at https://danlil240.github.io/Spectra/webgpu.html. For a page that only shows a plot, export
an SVG or PNG instead. Python and Rust have no interactive export for web pages: tell the user so.
