# C++ patterns

The Easy API takes `float` or `double` vectors for most 2D plots. Use `double` for large values
such as epoch times. All snippets link `spectra::spectra` and need C++20.

## Files without a window

```cpp
#include <spectra/easy.hpp>
#include <vector>

int main() {
    spectra::use_headless();       // before the first plot call; or SPECTRA_HEADLESS=1
    std::vector<float> x{0, 1, 2, 3}, y{0, 1, 4, 9};
    spectra::plot(x, y, "b-o").label("x^2");
    bool ok = spectra::savefig("out.png", {.width = 1920, .height = 1080})
           && spectra::savefig("out.pdf");
    return ok ? 0 : 1;
}
```

## Every plot call

In namespace `spectra`; each returns a series with `.label()`, `.color()`, `.opacity()` and so on.

| Call | Draws |
|---|---|
| `plot(x, y, "r--o")`, `scatter(x, y)`, `step(x, y)`, `stairs(values)` | Lines and points |
| `bar(x, heights)`, `bar({"a", "b"}, heights)`, `hist(values, bins)`, `boxplot()`, `violin()` | Statistics |
| `gca().states(x, names)` with a `std::vector<std::string>` such as `{"OK", "FAULT", "OK"}` | A strip of coloured bands, one colour per name |
| `band(x, low, high)`, `hline(y)`, `vline(x)`, `fplot(func, a, b)` | Bands, lines and functions |
| `imshow(v, cols, rows)`, `heatmap(...)`, `contour(z, cols, rows)`, `contourf(...)`, `colorbar("label")` | Grids |
| `rect`, `circle`, `ellipse`, `ring`, `polygon`, `arrow`, `shape_line`, `text_annotation` | Shapes and notes |
| `plot3`, `scatter3`, `surf`, `mesh`, `shapes3d` | 3D |

Axes and windows: `title`, `xlabel`, `ylabel`, `zlabel`, `xlim`, `ylim`, `zlim`, `grid`,
`legend`, `twinx`, `subplot`, `subplot3d`, `figure`, `tab`, `gcf`, `gca`, `gca3d`, `cla`.
Sliders and switches: `knob`, `knob_int`, `knob_bool`, `knob_choice`, `on_knob_change`.

```cpp
#include <spectra/easy.hpp>
#include <cmath>
#include <vector>

int main() {
    spectra::use_headless();
    const size_t n = 40;
    std::vector<float> axis(n), z(n * n);
    for (size_t i = 0; i < n; ++i) axis[i] = -2.0f + 4.0f * i / (n - 1);
    for (size_t r = 0; r < n; ++r)
        for (size_t c = 0; c < n; ++c)
            z[r * n + c] = std::exp(-axis[r] * axis[r] - axis[c] * axis[c]);
    spectra::subplot(1, 3, 1);
    spectra::hist(z, 20).label("values");
    spectra::subplot(1, 3, 2);
    spectra::contourf(z, n, n);
    spectra::colorbar("height");
    spectra::subplot3d(1, 3, 3);
    spectra::surf(axis, axis, z);
    return spectra::savefig("grid.png", {.width = 1500, .height = 500}) ? 0 : 1;
}
```

## 3D view, light and transparency

```cpp
#include <spectra/easy.hpp>
#include <cmath>
#include <vector>

int main() {
    spectra::use_headless();
    const size_t n = 60;
    std::vector<float> axis(n), z(n * n);
    for (size_t i = 0; i < n; ++i) axis[i] = -2.0f + 4.0f * i / (n - 1);
    for (size_t r = 0; r < n; ++r)
        for (size_t c = 0; c < n; ++c)
            z[r * n + c] = std::exp(-axis[r] * axis[r] - axis[c] * axis[c]);
    auto& ax = spectra::subplot3d(1, 1, 1);
    auto& hill = spectra::surf(axis, axis, z);
    hill.colormap(spectra::ColormapType::Viridis).opacity(0.6f);
    ax.camera().set_azimuth(120.0f).set_elevation(25.0f);     // degrees; the start is 45 and 30
    ax.light_mode(spectra::LightMode::Headlight);             // light from the camera
    ax.fog(0.3f);                                             // 0 to 1, fades with distance
    return spectra::savefig("view.png") ? 0 : 1;
}
```

- Ready views: `ax.camera().set_view_preset(spectra::Camera::ViewPreset::Top)`, also `Front`, `Back`,
  `Left`, `Right`, `Bottom` and `Isometric`. `ax.reset_camera()` goes back to the start.
- `set_distance(13.2f)` is the normal distance; below about 10 the picture cuts the box off. For a view
  without perspective use
  `set_projection(spectra::Camera::ProjectionMode::Orthographic).set_ortho_size(6.0f)`; 3 fills the picture
  for a view from the top or a side.
- `light_angles(azimuth, elevation)` turns the fixed light, `lighting_enabled(false)` shows the plain
  colours, `equal_aspect(true)` gives all three axes the same scale.
- Surfaces also have `colormap_alpha(true)` (low values become transparent), `wireframe(true)` and
  `specular(...)`.

## Hide the axes

`ax.show_axes(false)` leaves the data, title and legend of a 2D or 3D plot: no frame, grid, ticks or labels.
It is new in 0.9.0: with older releases the code does not compile.

## Animate

Create each series once, then change its data in `on_update`, which runs on every frame with the
time since the last frame and since the start. It works for 2D and 3D. This draws a growing 3D
line with a marker at its end:

```cpp
#include <spectra/easy.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

int main() {
    const size_t n = 600;
    std::vector<float> x(n), y(n), z(n);
    for (size_t i = 0; i < n; ++i) {
        float t = i * 0.0315f;
        x[i] = std::cos(t); y[i] = std::sin(t); z[i] = t / 10.0f;
    }
    spectra::subplot3d(1, 1, 1);
    auto& trail = spectra::plot3({x.data(), 1}, {y.data(), 1}, {z.data(), 1});
    auto& dot = spectra::scatter3({x.data(), 1}, {y.data(), 1}, {z.data(), 1});
    trail.label("path");
    dot.size(8.0f).label("now");
    spectra::xlim(-1.2f, 1.2f);            // fix the limits after the last plot call
    spectra::ylim(-1.2f, 1.2f);
    spectra::zlim(0.0f, 2.0f);

    const float length = 10.0f;            // play the data in 10 s
    size_t shown = 1;
    spectra::on_update(30.0f, [&](float /*dt*/, float t) {
        size_t k = std::min(n, static_cast<size_t>(t / length * n) + 1);
        for (; shown < k; ++shown) trail.append(x[shown], y[shown], z[shown]);
        dot.set_x({&x[k - 1], 1});
        dot.set_y({&y[k - 1], 1});
        dot.set_z({&z[k - 1], 1});
    });
    spectra::show();
}
```

- Choose the frame from `t`, not from a counter, so that a slow computer keeps the right speed.
- Replace data with `set_x` / `set_y` / `set_z`, or add points with `append`.
- Call `on_update` after the figures exist: it is attached to the figures made so far.
- With `App`, use `fig.animate().fps(30).on_frame([&](spectra::Frame& f) { ... }).play()` and
  `f.elapsed_seconds()`. To write a file instead, see Record a video.

## Live data with a slider

```cpp
#include <spectra/easy.hpp>
#include <cmath>

int main() {
    auto& line = spectra::plot().label("signal");
    auto& freq = spectra::knob("Frequency", 1.0f, 0.1f, 10.0f);   // name, start, min, max
    spectra::ylim(-1.5f, 1.5f);
    spectra::on_update([&](float /*dt*/, float t) {
        line.append(t, std::sin(freq.value * t));
        spectra::xlim(t - 10.0f, t);
    });
    spectra::show();
}
```

## Full control: App, Figure, Axes

```cpp
#include <spectra/spectra.hpp>
#include <vector>

int main() {
    spectra::App app;
    auto& fig = app.figure({.width = 1280, .height = 720});
    std::vector<float> x{0, 1, 2, 3}, a{0, 1, 4, 9}, b{9, 4, 1, 0};
    auto& top = fig.subplot(2, 1, 1);          // rows, cols, 1-based position
    top.line(x, a).label("up").color(spectra::colors::red);
    top.title("Up");
    auto& bottom = fig.subplot(2, 1, 2);
    bottom.scatter(x, b).label("down").size(6.0f);
    app.run();
}
```

`App` takes a config: `spectra::App app({.headless = true, .theme = "light"});`. Set
`.enable_automation = true` to let an agent drive the window (see
[app-control.md](app-control.md)).

## Very large data

A normal `line` or `plot` draws 10 million points without trouble. Use `chunked_line()` when the data
comes from a binary file, or when a stream runs for hours or weeks and its memory needs a limit:

```cpp
#include <spectra/chunked_series.hpp>
#include <spectra/spectra.hpp>
#include <cmath>
#include <fstream>
#include <vector>

int main() {
    std::vector<float> xy;                             // x0, y0, x1, y1, ... as 32-bit floats
    for (int i = 0; i < 1000000; ++i) {
        xy.push_back(i * 0.001f);
        xy.push_back(std::sin(i * 0.0001f));
    }
    std::ofstream("samples.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(xy.data()), xy.size() * sizeof(float));

    spectra::App app({.headless = true});              // without this a window opens
    auto& fig = app.figure({.width = 1200, .height = 500});
    auto& ax = fig.subplot(1, 1, 1);
    auto& line = ax.chunked_line();
    line.load_binary("samples.bin").label("samples");
    line.set_memory_budget(64 * 1024 * 1024);          // bytes, set after loading; the oldest points go
    line.append(1000.0, 0.5);                          // and it still takes live points
    fig.save_png("samples.png");
    app.run();
    return line.point_count() == 1000001 ? 0 : 1;
}
```

- `load_binary(path, offset_bytes, count)` skips a file header and reads `count` points (8 bytes each). For
  a file larger than the memory, load only its end. For all x values followed by all y values
  use `load_binary_columns(path, x_offset_bytes, y_offset_bytes, count)`.
- The limit counts the points of this line only: 8 bytes each, 16 with `double`. An index for fast drawing
  adds about a quarter, and the program itself needs memory too. Dropped points are gone from the plot.
- The data is read into memory. x must rise from point to point.
- Pass `double` to `append` for epoch times: a `float` cannot hold them exactly.

## Record a video

Needs the `ffmpeg` program on `PATH`.

```cpp
#include <spectra/spectra.hpp>
#include <cmath>
#include <vector>

int main() {
    spectra::App app({.headless = true});
    auto& fig = app.figure({.width = 640, .height = 480});
    auto& ax = fig.subplot(1, 1, 1);
    std::vector<float> x(200), y(200);
    for (size_t i = 0; i < x.size(); ++i) x[i] = i * 0.05f;
    auto& line = ax.line(x, y);
    ax.xlim(0.0f, 10.0f);
    ax.ylim(-1.2f, 1.2f);
    fig.animate().fps(30).duration(1.0f).on_frame([&](spectra::Frame& f) {
        for (size_t i = 0; i < x.size(); ++i) y[i] = std::sin(x[i] + 6.0f * f.elapsed_seconds());
        line.set_y(y);
    }).record("wave.mp4");
    app.run();
}
```

## Pixels in memory

```cpp
#include <spectra/easy_embed.hpp>
#include <vector>

int main() {
    std::vector<float> x{0, 1, 2, 3}, y{0, 1, 4, 9};
    auto image = spectra::render(x, y, {.width = 800, .height = 600, .title = "Squares"});
    return image.empty() ? 1 : 0;      // RGBA in image.data; .save_path writes a PNG
}
```

`render_multi`, `render_scatter`, `render_histogram` and `render_bar` work the same way.

## Publish a topic

```cpp
#include <spectra/topic.hpp>

int main() {
    spectra::Publisher::Options opts;
    opts.unit = "m/s^2";
    auto pub = spectra::Publisher::create("imu/accel_x", opts);
    if (!pub) return 1;
    for (int i = 0; i < 1000; ++i) pub->publish(i * 0.01, 9.8);
}
```

Samples published while no Spectra app or backend is running are dropped.

## Eigen, Qt and other programs

- Eigen: include `<spectra/eigen_easy.hpp>` instead of `easy.hpp` and pass `Eigen::VectorXf`
  to the plot calls. This needs Eigen on the include path.
- Qt6 widgets need Spectra built from source with Qt enabled:
  https://danlil240.github.io/Spectra/qt-embed.html
- Any other GUI, hover and click callbacks, plain C and the browser: [embedding.md](embedding.md).

More programs: https://github.com/danlil240/Spectra/tree/main/examples
