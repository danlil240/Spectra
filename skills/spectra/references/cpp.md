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

## Eigen and Qt

- Eigen: include `<spectra/eigen_easy.hpp>` instead of `easy.hpp` and pass `Eigen::VectorXf`
  to the plot calls. This needs Eigen on the include path.
- Qt6 widgets need Spectra built from source with Qt enabled:
  https://danlil240.github.io/Spectra/qt-embed.html

More programs: https://github.com/danlil240/Spectra/tree/main/examples
