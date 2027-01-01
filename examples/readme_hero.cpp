// readme_hero: renders the clips at the top of README.md as PNG frames.
//
//   readme_hero wave out_dir   a line, a ridge plot, a lit surface and a heatmap: one signal
//   readme_hero zoom out_dir   from 10 million points to single samples and back
//   readme_hero drone out_dir  a Fourier series draws a drone in 2D, which takes off in 3D
//
// All show the plot in Spectra's own window and loop without a seam.
// Headless, so it also runs over SSH.
// tools/make_readme_gif.sh turns the frames into docs/images/hero/*.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <spectra/embed.hpp>
#include <spectra/export.hpp>
#include <spectra/spectra.hpp>
#include <string>
#include <vector>

#include "ui/animation/dimension_transition.hpp"

namespace
{

using spectra::Color;

constexpr uint32_t WIDTH    = 2000;   // twice the GIF's
constexpr uint32_t HEIGHT   = 1100;
constexpr uint32_t CUT      = 52;     // rows at the bottom: the space of the hidden status bar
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

float smoothstep(float a, float b, float t)
{
    const float u = std::clamp((t - a) / (b - a), 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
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
    uint32_t              height;
    spectra::EmbedSurface surface{{.width             = WIDTH,
                                   .height            = height,
                                   .msaa              = 4,
                                   .dpi_scale         = SCALE,
                                   .theme             = "night",
                                   .show_imgui_chrome = true,
                                   .show_command_bar  = true,
                                   .show_nav_rail     = true,
                                   .show_legend       = false,
                                   .show_crosshair    = false}};
    spectra::Figure&      figure = surface.figure({.width = WIDTH, .height = height});

    explicit Clip(uint32_t rows = HEIGHT) : height(rows)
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
        return save_frames(dir,
                           FRAMES,
                           DURATION,
                           [&](double t, uint8_t* pixels)
                           {
                               update(static_cast<float>(t));
                               return surface.render_to_buffer(pixels);
                           });
    }

    // The same for draw(t, pixels), which draws the frame itself.
    template <typename Draw>
    int save_frames(const std::string& dir, int frames, double duration, Draw&& draw)
    {
        std::filesystem::create_directories(dir);
        std::vector<uint8_t> pixels(size_t{WIDTH} * height * 4);
        for (int i = 0; i < 40; ++i)   // until the window's own animations have ended
            draw(0.0, pixels.data());
        for (int i = 0; i < frames; ++i)
        {
            const std::string file = std::format("{}/{:03}.png", dir, i);
            if (!draw(duration * i / frames, pixels.data())
                || !spectra::ImageExporter::write_png(file, pixels.data(), WIDTH, height - CUT))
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

// ─── The drone ───────────────────────────────────────────────────────────────

using Point = std::complex<double>;

constexpr Color  CORAL{1.0f, 0.55f, 0.42f, 1.0f};
constexpr Color  PALE{0.80f, 0.91f, 1.0f, 1.0f};
constexpr double ARM   = 2.05;   // from the middle of the drone to a rotor
constexpr double FLOOR = -3.3;   // the 3D box is 2 * SIDE wide and high, from here up
constexpr double SIDE  = 5.5;

// A quadcopter from above as one closed curve, at equal steps along it.
std::vector<Point> quadcopter(size_t samples)
{
    constexpr double   ROTOR = 0.86, BODY = 0.62, HALF_ARM = 0.13;
    std::vector<Point> corners;
    for (int k = 0; k < 4; ++k)
    {
        const double at = PI * (0.25 + 0.5 * k);
        const double a = std::asin(HALF_ARM / BODY), b = std::asin(HALF_ARM / ROTOR);
        for (int i = 0; i < 40; ++i)
            corners.push_back(std::polar(BODY, at - PI / 2 + a + (PI / 2 - 2 * a) * i / 39));
        for (int i = 0; i < 160; ++i)
            corners.push_back(std::polar(1.0, at)
                              * (ARM + std::polar(ROTOR, PI + b + (2 * PI - 2 * b) * i / 159)));
    }
    corners.push_back(corners.front());
    std::vector<double> along{0.0};
    for (size_t i = 1; i < corners.size(); ++i)
        along.push_back(along.back() + std::abs(corners[i] - corners[i - 1]));

    std::vector<Point> out;
    for (size_t i = 0, c = 0; i < samples; ++i)
    {
        const double s = along.back() * static_cast<double>(i) / static_cast<double>(samples);
        while (along[c + 1] < s)
            ++c;
        out.push_back(corners[c]
                      + (corners[c + 1] - corners[c])
                            * ((s - along[c]) / (along[c + 1] - along[c])));
    }
    return out;
}

// One circle of a Fourier series: where its arm starts, and how many turns it makes.
struct Circle
{
    Point  arm;
    double turns;

    Point at(double s) const { return arm * std::polar(1.0, 2.0 * PI * turns * s); }
};

// The largest circles of the series of a closed curve, largest first.
std::vector<Circle> fourier_series(const std::vector<Point>& curve, size_t count)
{
    std::vector<Circle> circles;
    for (int turns = -400; turns <= 400; ++turns)
    {
        Point sum;
        for (size_t i = 0; i < curve.size(); ++i)
            sum += curve[i]
                   * std::polar(1.0,
                                -2.0 * PI * turns * static_cast<double>(i)
                                    / static_cast<double>(curve.size()));
        circles.push_back({sum / static_cast<double>(curve.size()), static_cast<double>(turns)});
    }
    std::ranges::sort(circles, std::greater{}, [](const Circle& c) { return std::abs(c.arm); });
    circles.resize(count);
    return circles;
}

int drone(const std::string& dir)
{
    constexpr double LENGTH = 11.6;   // seconds, at 25 frames each

    const std::vector<Circle> circles = fourier_series(quadcopter(4096), 90);
    const auto                shape   = [&](double s)
    {
        Point sum;
        for (const Circle& c : circles)
            sum += c.at(s);
        return sum;
    };

    Clip clip{1180};   // all of the tool bar
    clip.surface.inject_mouse_move(-9000.0f, -9000.0f);
    auto& figure             = clip.figure;
    auto& style              = figure.style();
    style.constrained_layout = false;   // the 2D and the 3D plot have the same area
    const auto margins       = [&](float deep)
    {
        style.margin_left   = std::lerp(54.0f, 6.0f, deep);
        style.margin_right  = std::lerp(32.0f, 6.0f, deep);
        style.margin_top    = std::lerp(16.0f, 6.0f, deep);
        style.margin_bottom = std::lerp(38.0f, 6.0f, deep);
    };

    // Two plots take turns in the figure: a 2D one and a 3D one.
    figure.subplot3d(1, 1, 1);
    std::unique_ptr<spectra::AxesBase> deep_plot = std::move(figure.all_axes_mut().front());
    figure.all_axes_mut().clear();
    auto&                          deep = static_cast<spectra::Axes3D&>(*deep_plot);
    auto&                          flat = figure.subplot(1, 1, 1);
    std::unique_ptr<spectra::Axes> flat_plot;   // while it is not in the figure
    // The grid and the ticks of the 2D plot, to fade out over the 3D one.
    auto frame = std::make_unique<spectra::Axes>();
    frame->line(std::vector{0.0f}, std::vector{0.0f});   // else the window says "No data yet"
    for (auto* axes : {&flat, frame.get()})
        axes->axis_style().grid_color = {0.50f, 0.66f, 0.84f, 0.24f};

    std::vector<uint8_t> pixels(size_t{WIDTH} * clip.height * 4), faded(pixels.size());
    margins(1.0f);
    clip.surface.render_to_buffer(pixels.data());
    const spectra::Rect deep_area = flat.viewport();
    margins(0.0f);
    clip.surface.render_to_buffer(pixels.data());
    const spectra::Rect       flat_area = flat.viewport();
    const spectra::AxisLimits up{-3.3, 3.3};
    const spectra::AxisLimits right{-4.1, -4.1 + 6.6 * flat_area.w / flat_area.h};
    flat.xlim(right.min, right.max);
    flat.ylim(up.min, up.max);

    const spectra::PlotView flat_view =
        spectra::view_of_flat(spectra::FlatPlane::XY, right, up, flat_area);
    const spectra::Camera home = deep.camera();

    // The ground.
    constexpr int      N = 221, STEP = 5;
    std::vector<float> g(N), z(size_t{N} * N), row(N), row_z(N);
    for (int i = 0; i < N; ++i)
        g[static_cast<size_t>(i)] = static_cast<float>(SIDE * (2.0 * i / (N - 1) - 1.0));
    auto& ground = deep.surface(g, g, z)
                       .colormap(surface_colors(1.0f))
                       .colormap_range(FLOOR + 0.1f, FLOOR + 2.15f)
                       .ambient(0.50f)
                       .specular(0.25f)
                       .shininess(40.0f);
    deep.light_mode(spectra::LightMode::Fixed);
    deep.light_dir(-0.5f, -0.35f, 0.8f);
    std::vector<spectra::LineSeries3D*> ridges;
    for (int j = 0; j < N; j += STEP)
        ridges.push_back(&deep.line3d(g, row, row_z).width(1.2f).color(CYAN));

    // The strokes of one frame, in the plot that is shown.
    struct Stroke
    {
        spectra::LineSeries*   flat = nullptr;
        spectra::LineSeries3D* deep = nullptr;
    };
    std::vector<Stroke> strokes;
    size_t              used  = 0;
    bool                is_3d = false;
    std::vector<float>  px, py, pz;

    auto update = [&](double t, spectra::PlotView& view) -> float
    {
        const auto ramp = [t](double a, double b)
        {
            return static_cast<double>(
                smooth(static_cast<float>(a), static_cast<float>(b), static_cast<float>(t)));
        };
        const double drawn  = 0.35 * ramp(0.2, 4.6) + 0.65 * std::clamp((t - 0.2) / 4.4, 0.0, 1.0);
        const double ink    = 1.0 - ramp(10.9, 11.35);   // of the drone
        const double series = 1.0 - ramp(4.5, 5.0) + ramp(11.15, 11.6);
        const double pen    = t < 8.0 ? drawn : 0.0;   // at the end it is back at the start
        const double turn   = ramp(4.8, 6.1) * (1.0 - ramp(9.6, 10.9));
        const double shown  = ramp(5.2, 6.7) * (1.0 - ramp(9.2, 10.3));
        const double lift   = ramp(5.7, 7.1) * (1.0 - ramp(9.3, 10.5));
        const double spin   = std::max(0.0, t - 5.2);

        // Which plot is in the figure.
        is_3d = turn > 0.0;
        if (is_3d && !flat_plot)
        {
            flat_plot = std::move(figure.axes_mut().front());
            figure.axes_mut().clear();
            figure.all_axes_mut().push_back(std::move(deep_plot));
        }
        else if (!is_3d && flat_plot)
        {
            deep_plot = std::move(figure.all_axes_mut().front());
            figure.all_axes_mut().clear();
            figure.axes_mut().clear();
            figure.axes_mut().push_back(std::move(flat_plot));
        }
        margins(static_cast<float>(turn));

        const double azimuth = -62.0 + 8.0 * (t - 7.5);
        if (is_3d)
        {
            // The same movement as View > Show in 3D in the app.
            deep.camera() = home;
            deep.camera()
                .set_fov(34.0f)
                .set_target({0.0, 0.0, -1.55})
                .set_azimuth(static_cast<float>(azimuth))
                .set_elevation(24.0f)
                .set_distance(8.7f);
            deep.xlim(-SIDE, SIDE);
            deep.ylim(-SIDE, SIDE);
            deep.zlim(FLOOR, FLOOR + 2.0 * SIDE);
            deep.place_plot_area(deep_area);
            view = spectra::view_between(flat_view, spectra::view_of_3d(deep), turn);
            spectra::apply_view(view, deep);
        }

        // The drone flies a figure of eight and leans into the turns.
        const auto path = [](double at)
        {
            const double turned = 2.0 * PI * smooth(7.0f, 9.5f, static_cast<float>(at));
            return Point{1.9 * std::sin(turned), 0.9 * std::sin(2.0 * turned)};
        };
        const Point drone = path(t);
        const Point push  = (path(t + 0.05) - 2.0 * drone + path(t - 0.05)) / 0.0025;
        const Point lean =
            push * (0.28 * std::tanh(std::abs(push) / 45.0) / std::max(std::abs(push), 1e-6));
        const double height  = -1.0 + 1.9 * lift + 0.14 * std::sin(2.4 * t) * lift;
        const Point  heading = std::polar(1.0, 0.35 * lift * std::sin(0.8 * (t - 5.7)));

        used = 0;
        const auto stroke =
            [&](const std::vector<Point>& points, const Color& color, double opacity, float width)
        {
            px.clear();
            py.clear();
            pz.clear();
            for (const Point& p : points)
            {
                const Point  q   = p * heading;
                const double nod = q.real() * lean.real() + q.imag() * lean.imag();
                px.push_back(static_cast<float>(q.real() + drone.real()));
                py.push_back(static_cast<float>(q.imag() + drone.imag()));
                pz.push_back(static_cast<float>(height - nod));
            }
            if (used == strokes.size())
                strokes.push_back({&flat.line(px, py), &deep.line3d(px, py, pz)});
            const Stroke& s     = strokes[used++];
            const auto    alpha = static_cast<float>(opacity);
            if (is_3d)
                s.deep->set_x(px)
                    .set_y(py)
                    .set_z(pz)
                    .width(width)
                    .color(color)
                    .opacity(alpha)
                    .visible(alpha > 0.004f);
            else
                s.flat->set_x(px).set_y(py).width(width).color(color).opacity(alpha).visible(
                    alpha > 0.004f);
        };

        if (shown > 0.0)
        {
            const double first =
                1.0 + 4.2 * std::max(0.0, t - 5.9);   // the first wave runs outwards
            const Point below    = path(t - 0.15);
            const auto  floor_at = [&](double x, double y)
            {
                const double r    = std::sqrt(std::norm(Point{x, y} - 0.6 * below) + 0.35);
                const double ring = 0.55 * std::cos(2.6 * r - 6.9 * t) * std::exp(-r / 6.0) * lift
                                    / (1.0 + std::exp((r - first) * 1.8));
                const double swell =
                    0.28 * std::sin(0.8 * x + 0.9 * t) * std::cos(0.7 * y - 0.6 * t);
                const double dent = 0.45 * std::exp(-r * r / 1.6) * lift;
                return FLOOR + 0.05 + (ring + swell + 1.05 - dent) * shown;
            };
            for (size_t j = 0; j < g.size(); ++j)
                for (size_t i = 0; i < g.size(); ++i)
                    z[j * g.size() + i] = static_cast<float>(floor_at(g[i], g[j]));
            ground.set_data(g, g, z);
            for (size_t k = 0; k < ridges.size(); ++k)
            {
                const size_t j = k * STEP;
                for (size_t i = 0; i < g.size(); ++i)
                {
                    row[i]   = g[j];
                    row_z[i] = z[j * g.size() + i] + 0.015f;
                }
                ridges[k]->set_x(g).set_y(row).set_z(row_z).opacity(
                    static_cast<float>(0.55 * shown));
            }
        }
        ground
            .colormap(
                surface_colors(static_cast<float>(smooth(0.0f, 0.5f, static_cast<float>(shown)))))
            .visible(shown > 0.004);
        for (auto* ridge : ridges)
            ridge->visible(shown > 0.01);

        // The circles, each at the tip of the last one.
        if (series > 0.0)
        {
            std::vector<Point> joints{Point{}}, ring(91);
            for (const Circle& c : circles)
                joints.push_back(joints.back() + c.at(pen));
            for (size_t i = 0; i < 26; ++i)
            {
                const double radius = std::abs(circles[i].arm);
                if (radius < 0.012)
                    continue;
                for (size_t k = 0; k < ring.size(); ++k)
                    ring[k] =
                        joints[i] + std::polar(radius, 2.0 * PI * static_cast<double>(k) / 90.0);
                stroke(ring, PALE, series * (i < 6 ? 0.60 : 0.42), 1.5f);
            }
            stroke(joints, PALE, 0.95 * series, 2.0f);
        }
        if (series > 0.0)   // the height of the pen as a wave that runs out of it
        {
            constexpr double   TURN = 0.62, FROM = 3.6;
            const double       width = right.max - FROM;
            std::vector<Point> wave;
            const double       back = std::min(pen, TURN);
            for (int i = 0; i <= 700; ++i)
            {
                const double s = back * i / 700.0;
                wave.push_back({FROM + width * s / TURN, shape(pen - s).imag()});
            }
            stroke({shape(pen), wave.front()}, PALE, 0.45 * series, 1.2f);
            stroke(wave, GLOW, 0.20 * series, 7.0f);
            stroke(wave, CYAN, 0.95 * series, 2.4f);
            stroke({wave.front(), wave.front() + 0.01}, CYAN, series, 8.0f);
        }
        if (drawn > 0.0 && ink > 0.0)
        {
            std::vector<Point> line;
            const int          points = std::max(8, static_cast<int>(1800 * drawn));
            for (int i = 0; i <= points; ++i)
                line.push_back(shape(drawn * i / points));
            stroke(line, CORAL, 0.10 * ink, 14.0f);
            stroke(line, CORAL, 0.20 * ink, 7.0f);
            stroke(line, CORAL, ink, 3.2f);
        }
        if (series > 0.0)
            stroke({shape(pen), shape(pen) + 0.01}, WHITE, series, 12.0f);
        const double blades = ramp(5.2, 5.6) * (1.0 - ramp(9.9, 10.5));
        if (blades > 0.0)
            for (int k = 0; k < 4; ++k)
                for (int j = 0; j < 5; ++j)   // the blades and their trail
                {
                    constexpr std::array<double, 5> TRAIL{0.95, 0.5, 0.3, 0.18, 0.1};
                    const double                    angle = 9.0 * std::pow(std::min(spin, 1.2), 2.0)
                                         + 21.6 * std::max(0.0, spin - 1.2)
                                         - 0.16 * j * std::min(spin, 1.0);
                    const Point rotor = std::polar(ARM, PI * (0.25 + 0.5 * k));
                    const Point blade = std::polar(0.76, k % 2 ? angle : -angle);
                    stroke({rotor - blade, rotor + blade},
                           WHITE,
                           TRAIL[static_cast<size_t>(j)] * blades,
                           2.8f);
                }
        for (size_t i = used; i < strokes.size(); ++i)
            is_3d ? strokes[i].deep->visible(false) : strokes[i].flat->visible(false);
        return static_cast<float>(1.0 - turn);
    };

    // Draws the frame at t.  While the plot turns, the 2D grid fades out and the 3D box in.
    auto draw = [&](double t, uint8_t* out)
    {
        spectra::PlotView view;
        const float       flatness = update(t, view);
        if (!is_3d)
            return clip.surface.render_to_buffer(out);

        const float grid = smoothstep(0.7f, 0.97f, flatness);
        const float box  = 1.0f - smoothstep(0.45f, 0.7f, flatness);
        figure.axes_mut().clear();
        if (grid > 0.0f)
        {
            frame->xlim(view.limits[0].min, view.limits[0].max);
            frame->ylim(view.limits[1].min, view.limits[1].max);
            figure.axes_mut().push_back(std::move(frame));
        }
        deep.show_axes(box > 0.0f);
        bool ok = clip.surface.render_to_buffer(out);
        if (const float opacity = grid > 0.0f ? grid : box; opacity > 0.0f && opacity < 1.0f)
        {
            deep.show_axes(false);
            if (grid > 0.0f)
                figure.axes_mut().front()->show_axes(false);
            ok = ok && clip.surface.render_to_buffer(faded.data());
            for (size_t i = 0; i < faded.size(); ++i)
                out[i] = static_cast<uint8_t>(std::lround(
                    std::lerp(static_cast<float>(faded[i]), static_cast<float>(out[i]), opacity)));
        }
        if (grid > 0.0f)
        {
            frame = std::move(figure.axes_mut().front());
            frame->show_axes(true);
            figure.axes_mut().clear();
        }
        return ok;
    };
    return clip.save_frames(dir, static_cast<int>(LENGTH * 25.0), LENGTH, draw);
}

}   // namespace

int main(int argc, char** argv)
{
    const std::string scene = argc == 3 ? argv[1] : "";
    if (scene == "wave")
        return wave(argv[2]);
    if (scene == "zoom")
        return zoom(argv[2]);
    if (scene == "drone")
        return drone(argv[2]);
    std::cerr << "usage: readme_hero wave|zoom|drone out_dir\n";
    return 2;
}
