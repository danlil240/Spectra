// readme_hero: renders the clips at the top of README.md as PNG frames.
//
//   readme_hero wave out_dir   a line, a ridge plot, a lit surface and a heatmap: one signal
//   readme_hero zoom out_dir   from 10 million points to single samples and back
//
// Both show the plot in Spectra's own window and loop without a seam.
// Headless, so it also runs over SSH.
// tools/make_readme_gif.sh turns the frames into docs/images/hero/*.gif.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <spectra/embed.hpp>
#include <spectra/export.hpp>
#include <spectra/spectra.hpp>
#include <string>
#include <vector>

namespace
{

using spectra::Color;

constexpr uint32_t WIDTH    = 2000;   // twice the GIF's
constexpr uint32_t HEIGHT   = 1100;
constexpr uint32_t SAVED    = 1048;   // rows: the space of the hidden status bar is cut off
constexpr float    SCALE    = 1.8f;   // pixels per logical pixel, the unit of widths and margins
constexpr int      FRAMES   = 135;    // 8.1 s of 6/100 s frames
constexpr float    DURATION = 9.0f;   // the time the scenes below are written in
constexpr float    PI       = 3.14159265358979f;

// The canvas of the "night" theme, and the colours of the banner.
constexpr Color BACKGROUND{0.0392f, 0.0627f, 0.0941f, 1.0f};
constexpr Color BLUE{0.13f, 0.33f, 0.95f, 1.0f};
constexpr Color INDIGO{0.36f, 0.28f, 0.95f, 1.0f};
constexpr Color GLOW{0.10f, 0.68f, 1.0f, 1.0f};
constexpr Color CYAN{0.36f, 0.92f, 0.96f, 1.0f};
constexpr Color WHITE{0.92f, 1.0f, 1.0f, 1.0f};

// 0 before a, 1 after b, with no jump in speed or acceleration.
float smooth(float a, float b, float t)
{
    const float u = std::clamp((t - a) / (b - a), 0.0f, 1.0f);
    return u * u * u * (u * (6.0f * u - 15.0f) + 10.0f);
}

Color mix(const Color& a, const Color& b, float s)
{
    return {a.r + (b.r - a.r) * s, a.g + (b.g - a.g) * s, a.b + (b.b - a.b) * s, 1.0f};
}

// A smooth periodic curve through its keys (time, value) that never overshoots
// them (monotone cubic).
struct Track
{
    std::vector<std::array<float, 2>> keys;

    float operator()(float t) const
    {
        const int n   = static_cast<int>(keys.size());
        auto      key = [&](int i)
        {
            const int turn = i < 0 ? -1 : i / n;
            auto      k    = keys[static_cast<size_t>(i - turn * n)];
            k[0] += static_cast<float>(turn) * DURATION;
            return k;
        };
        auto slope = [&](int i)
        {
            const auto  a = key(i - 1), b = key(i), c = key(i + 1);
            const float h0 = b[0] - a[0], h1 = c[0] - b[0];
            const float d0 = (b[1] - a[1]) / h0, d1 = (c[1] - b[1]) / h1;
            if (d0 * d1 <= 0.0f)
                return 0.0f;
            const float w0 = 2.0f * h1 + h0, w1 = h1 + 2.0f * h0;
            return (w0 + w1) / (w0 / d0 + w1 / d1);
        };
        int i = 0;
        while (i + 1 < n && keys[static_cast<size_t>(i + 1)][0] <= t)
            ++i;
        const auto  a = key(i), b = key(i + 1);
        const float h = b[0] - a[0], u = (t - a[0]) / h, u2 = u * u, u3 = u2 * u;
        return (2.0f * u3 - 3.0f * u2 + 1.0f) * a[1] + (u3 - 2.0f * u2 + u) * h * slope(i)
               + (3.0f * u2 - 2.0f * u3) * b[1] + (u3 - u2) * h * slope(i + 1);
    }
};

// A figure in Spectra's window, drawn offscreen.  There is no status bar: its
// frame rate would be the speed of writing PNG files.
struct Clip
{
    spectra::EmbedSurface surface{{.width             = WIDTH,
                                   .height            = HEIGHT,
                                   .msaa              = 4,
                                   .dpi_scale         = SCALE,
                                   .theme             = "night",
                                   .show_imgui_chrome = true,
                                   .show_command_bar  = true,
                                   .show_nav_rail     = true,
                                   .show_legend       = false,
                                   .show_crosshair    = false}};
    spectra::Figure&      figure = surface.figure({.width = WIDTH, .height = HEIGHT});

    Clip()
    {
        auto& style               = figure.style();
        style.background          = BACKGROUND;
        style.background_override = true;
        style.margin_top = style.margin_bottom = 20.0f;
        // What the window keeps free for the inspector's handle, on both sides.
        style.margin_left = style.margin_right = 32.0f;
    }

    // Calls update(t) and saves the figure, for each frame.  Returns main()'s result.
    template <typename Update>
    int save(const std::string& dir, Update&& update)
    {
        std::filesystem::create_directories(dir);
        std::vector<uint8_t> pixels(size_t{WIDTH} * HEIGHT * 4);
        for (int i = 0; i < 40; ++i)   // until the window's own animations have ended
        {
            update(0.0f);
            surface.render_to_buffer(pixels.data());
        }
        for (int i = 0; i < FRAMES; ++i)
        {
            update(DURATION * static_cast<float>(i) / FRAMES);
            const std::string file = std::format("{}/{:03}.png", dir, i);
            if (!surface.render_to_buffer(pixels.data())
                || !spectra::ImageExporter::write_png(file, pixels.data(), WIDTH, SAVED))
            {
                std::cerr << "cannot render or write " << file << "\n";
                return 1;
            }
        }
        return 0;
    }
};

// ─── The wave ────────────────────────────────────────────────────────────────

constexpr float DEPTH = 1.6875f;   // x is -3 .. 3 and y this: 16:9 from above
constexpr int   NX    = 384;
constexpr int   NY    = 216;
constexpr int   ROWS  = 44;

// Two plane waves and two drops, all periodic in DURATION.
float height(float x, float y, float t)
{
    const float w = 2.0f * PI * t / DURATION;
    const float r = std::sqrt((x - 0.7f) * (x - 0.7f) + (y - 0.35f) * (y - 0.35f) + 0.05f);
    const float q = std::sqrt((x + 1.6f) * (x + 1.6f) + (y + 0.5f) * (y + 0.5f) + 0.05f);
    return 0.46f * std::sin(1.7f * x + 0.9f * y - w)
           + 0.30f * std::sin(2.9f * x - 1.7f * y + 1.3f - 2.0f * w)
           + 0.62f * std::sin(4.6f * r - 3.0f * w) * std::exp(-r * r / 2.0f)
           + 0.42f * std::sin(5.4f * q - 3.0f * w + 1.0f) * std::exp(-q * q / 1.2f);
}

// The surface's colormap, faded in from the background.
spectra::Colormap surface_colors(float shown)
{
    std::array<Color, 7> stops{Color{0.035f, 0.055f, 0.15f, 1.0f},
                               Color{0.10f, 0.09f, 0.36f, 1.0f},
                               Color{0.20f, 0.16f, 0.70f, 1.0f},
                               Color{0.16f, 0.40f, 0.98f, 1.0f},
                               Color{0.08f, 0.70f, 0.98f, 1.0f},
                               CYAN,
                               WHITE};
    for (Color& c : stops)
        c = mix(BACKGROUND, c, shown);
    return spectra::Colormap::from_colors(stops);
}

int wave(const std::string& dir)
{
    Clip  clip;
    auto& ax = clip.figure.subplot3d(1, 1, 1);
    ax.show_axes(false);
    ax.xlim(-3.0, 3.0);
    ax.ylim(-3.0, 3.0);
    ax.light_mode(spectra::LightMode::Fixed);

    std::vector<float> x(NX), y(NY), z(static_cast<size_t>(NX) * NY), row_y(NX), row_z(NX);
    for (int i = 0; i < NX; ++i)
        x[static_cast<size_t>(i)] = -3.0f + 6.0f * static_cast<float>(i) / (NX - 1);
    for (int j = 0; j < NY; ++j)
        y[static_cast<size_t>(j)] = DEPTH * (2.0f * static_cast<float>(j) / (NY - 1) - 1.0f);
    auto& surface = ax.surface(x, y, z).colormap_range(-1.15f, 1.12f).shininess(46.0f);

    std::vector<spectra::LineSeries3D*> rows;
    for (int r = 0; r < ROWS; ++r)
        rows.push_back(&ax.line3d(x, row_y, row_z)
                            .width(1.4f)
                            .color(mix(CYAN, INDIGO, static_cast<float>(r) / (ROWS - 1))));
    // The first line: wide faint copies under a bright one glow.
    struct Glow
    {
        float                  width, opacity;
        Color                  color;
        spectra::LineSeries3D* line = nullptr;
    };
    std::array<Glow, 4> front{Glow{18.0f, 0.05f, GLOW},
                              Glow{10.0f, 0.09f, GLOW},
                              Glow{5.0f, 0.22f, GLOW},
                              Glow{2.4f, 1.0f, mix(CYAN, WHITE, 0.8f)}};
    for (Glow& g : front)
        g.line = &ax.line3d(x, row_y, row_z).width(g.width).color(g.color);

    //                      line                       ridges          surface heatmap line
    const Track elevation{{{0.0f, 0.0f},
                           {0.9f, 0.0f},
                           {2.5f, 27.0f},
                           {4.2f, 33.0f},
                           {5.3f, 36.0f},
                           {6.6f, 90.0f},
                           {7.3f, 90.0f},
                           {8.8f, 0.0f}}};
    const Track azimuth{{{0.0f, -90.0f},
                         {0.9f, -90.0f},
                         {2.5f, -76.0f},
                         {4.2f, -57.0f},
                         {5.3f, -60.0f},
                         {6.6f, -90.0f},
                         {8.8f, -90.0f}}};
    const Track distance{{{0.0f, 5.95f},
                          {0.9f, 5.95f},
                          {2.5f, 6.1f},
                          {4.2f, 5.9f},
                          {5.3f, 6.0f},
                          {6.6f, 4.95f},
                          {7.3f, 4.95f},
                          {8.8f, 5.95f}}};
    const Track relief{{{0.0f, 0.62f},
                        {0.9f, 0.62f},
                        {2.5f, 0.70f},
                        {4.2f, 0.74f},
                        {5.3f, 0.70f},
                        {6.6f, 0.04f},
                        {7.3f, 0.04f},
                        {8.8f, 0.62f}}};

    auto update = [&](float t)
    {
        for (size_t j = 0; j < y.size(); ++j)
            for (size_t i = 0; i < x.size(); ++i)
                z[j * x.size() + i] = height(x[i], y[j], t);
        surface.set_data(x, y, z);
        const float shown = smooth(2.5f, 3.9f, t) * (1.0f - smooth(7.3f, 8.4f, t));
        const float lit   = smooth(2.4f, 3.6f, t) * (1.0f - smooth(5.5f, 6.5f, t));
        surface.colormap(surface_colors(shown));
        surface.ambient(1.0f - 0.60f * lit).specular(0.002f + 0.60f * lit);

        // A flat box flattens the surface into the heatmap.
        const float flat = 1.0f / relief(t);
        ax.zlim(-3.0f * flat, 3.0f * flat);
        ax.light_dir(-0.6f, -0.25f, 0.63f * flat);
        const float down = smooth(1.2f, 3.4f, t) * (1.0f - smooth(5.0f, 6.5f, t));
        ax.camera().set_target({0.0f, -0.10f * down, -0.42f * down});
        ax.camera().set_azimuth(azimuth(t)).set_elevation(elevation(t)).set_distance(distance(t));

        auto place = [&](spectra::LineSeries3D& line, float at, float opacity, float nearer = 0.0f)
        {
            for (size_t i = 0; i < x.size(); ++i)
            {
                row_y[i] = at - nearer;
                row_z[i] = height(x[i], at, t) + 0.012f * flat;   // just above the surface
            }
            line.set_x(x).set_y(row_y).set_z(row_z).opacity(opacity);
            line.visible(opacity > 0.004f);
        };
        for (int r = 0; r < ROWS; ++r)
        {
            const float back = static_cast<float>(r) / (ROWS - 1);
            place(*rows[static_cast<size_t>(r)],
                  DEPTH * (2.0f * back - 1.0f),
                  smooth(0.8f + 1.1f * back, 1.5f + 1.1f * back, t) * (1.0f - smooth(2.9f, 4.2f, t))
                      * (0.95f - 0.35f * back));
        }
        const float alone  = std::max(1.0f - smooth(2.4f, 3.6f, t), smooth(7.6f, 8.6f, t));
        float       nearer = 0.0f;   // each copy before the last, or they show through each other
        for (const Glow& g : front)
            place(*g.line, -DEPTH, g.opacity * alone, nearer += 0.004f);
    };
    return clip.save(dir, update);
}

// ─── The zoom ────────────────────────────────────────────────────────────────

constexpr size_t POINTS  = 10'000'000;
constexpr double TARGET  = 6'180'000.0;   // the sample zoomed in on
constexpr double CLOSEST = 70.0;          // points in view at the end

// Bursts inside bursts, so there is something to see at every zoom level.
std::vector<float> recording()
{
    auto swell = [](double at, double centre, double width)
    { return std::exp(-std::pow((at - centre) / width, 2.0)); };
    auto pulse = [](double at, double period, double low, double sharp)
    { return low + (1.0 - low) * std::pow(0.5 + 0.5 * std::cos(2.0 * PI * at / period), sharp); };

    std::vector<float> y(POINTS);
    uint32_t           random = 12345;
    for (size_t i = 0; i < POINTS; ++i)
    {
        const double at = static_cast<double>(i) - TARGET;
        const double u  = static_cast<double>(i) / POINTS;
        const double loudness =
            std::min(1.0,
                     0.10 + 0.90 * swell(u, 0.618, 0.085) + 0.62 * swell(u, 0.27, 0.10)
                         + 0.36 * swell(u, 0.86, 0.05));
        random             = random * 1664525u + 1013904223u;
        const double noise = 0.03 * (static_cast<double>(random >> 8) / 16777216.0 - 0.5);
        y[i] =
            static_cast<float>(loudness
                               * (pulse(at, 310'000.0, 0.22, 2.0) * pulse(at, 21'000.0, 0.18, 3.0)
                                      * pulse(at, 900.0, 0.30, 2.0) * std::cos(2.0 * PI * at / 26.0)
                                  + noise));
    }
    return y;
}

std::string with_commas(long long value)
{
    std::string s = std::to_string(value);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3)
        s.insert(static_cast<size_t>(i), ",");
    return s;
}

int zoom(const std::string& dir)
{
    Clip  clip;
    auto& ax = clip.figure.subplot(1, 1, 1);
    ax.ylim(-1.28, 1.78);

    const std::vector<float> y = recording();
    std::vector<float>       x(POINTS);
    for (size_t i = 0; i < POINTS; ++i)
        x[i] = static_cast<float>(i);
    // Sums of squares up to each sample, for the loudness of any range.
    std::vector<double> energy(POINTS + 1, 0.0);
    for (size_t i = 0; i < POINTS; ++i)
        energy[i + 1] = energy[i] + static_cast<double>(y[i]) * y[i];

    // Glow and dots are for the close-up: only the samples around the target.
    auto near_target = [](const std::vector<float>& v, size_t count)
    { return std::span(v).subspan(static_cast<size_t>(TARGET) - count / 2, count); };
    auto& halo = ax.line(near_target(x, 6000), near_target(y, 6000)).width(11.0f).color(GLOW);
    auto& glow = ax.line(near_target(x, 6000), near_target(y, 6000)).width(5.5f).color(GLOW);
    auto& line = ax.line(x, y);
    constexpr size_t   COLUMNS = 360;
    std::vector<float> band_x(COLUMNS), low(COLUMNS), high(COLUMNS);
    auto&              loudness = ax.band(band_x, low, high);
    loudness.show_edges(false).fill_opacity(1.0f).color(Color{0.30f, 0.84f, 1.0f, 1.0f});
    auto& dots = ax.scatter(near_target(x, 400), near_target(y, 400)).size(10.5f).color(WHITE);

    auto& count = ax.text(0.0f, 0.0f, "").font_size(53.0f).color(WHITE);
    auto& caption =
        ax.text(0.0f, 0.0f, "in view").font_size(36.0f).color(Color{0.52f, 0.66f, 0.82f, 1.0f});

    auto update = [&](float t)
    {
        const double in   = smooth(0.8f, 4.3f, t) * (1.0f - smooth(5.3f, 8.8f, t));
        const double span = POINTS * std::pow(CLOSEST / POINTS, in);
        // The target drifts to the middle of the view on the way in.
        const double left  = TARGET - (0.618 + (0.5 - 0.618) * in) * span;
        const double right = left + span;
        ax.xlim(left, right);

        const auto  close = static_cast<float>(in);
        const float near  = smooth(0.62f, 0.90f, close);
        line.width(1.1f + 1.7f * near).color(mix(BLUE, Color{0.50f, 0.93f, 1.0f, 1.0f}, near));
        halo.opacity(0.10f * near);
        glow.opacity(0.20f * near);
        const float dotted = smooth(0.90f, 1.0f, close);
        dots.opacity(dotted).visible(dotted > 0.004f);

        // The loud core of the signal (RMS), as audio editors draw it.
        for (size_t k = 0; k < COLUMNS; ++k)
        {
            const double middle = left + span * static_cast<double>(k) / (COLUMNS - 1);
            const double half   = 2.0 * span / COLUMNS;
            const double last   = static_cast<double>(POINTS) - 1.0;
            const auto   from   = static_cast<size_t>(std::clamp(middle - half, 0.0, last));
            const auto   to     = static_cast<size_t>(
                std::clamp(middle + half, static_cast<double>(from) + 1.0, last + 1.0));
            const double rms =
                std::sqrt((energy[to] - energy[from]) / static_cast<double>(to - from));
            band_x[k] = static_cast<float>(middle);
            high[k]   = static_cast<float>(rms);
            low[k]    = -high[k];
        }
        const float wide = 1.0f - smooth(0.50f, 0.70f, close);
        loudness.set_data(band_x, low, high);
        loudness.opacity(0.85f * wide).visible(wide > 0.004f);

        const double shown  = std::min(right, static_cast<double>(POINTS)) - std::max(left, 0.0);
        const auto   text_x = static_cast<float>(left + 0.035 * span);
        count.text(with_commas(std::llround(shown)) + " points");
        count.position(text_x, 1.38f);
        caption.position(text_x, 1.13f);
    };
    return clip.save(dir, update);
}

}   // namespace

int main(int argc, char** argv)
{
    const std::string scene = argc == 3 ? argv[1] : "";
    if (scene == "wave")
        return wave(argv[2]);
    if (scene == "zoom")
        return zoom(argv[2]);
    std::cerr << "usage: readme_hero wave|zoom out_dir\n";
    return 2;
}
