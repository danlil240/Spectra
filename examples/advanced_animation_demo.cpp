// Advanced Animation Demo
// Drives four parameters of a sine wave (phase, amplitude, frequency and offset)
// from one Figure::animate() callback.
//
// The callback computes everything from Frame::elapsed_seconds(), which follows the
// timeline playhead, so play / pause, stepping, scrubbing and looping all work.

#include <cmath>
#include <cstddef>
#include <iostream>
#include <spectra/spectra.hpp>
#include <vector>

namespace
{
constexpr float TWO_PI       = 6.2831853f;
constexpr float LOOP_SECONDS = 8.0f;

struct AnimatedWave
{
    std::vector<float> x, y;
    float              phase     = 0.0f;
    float              amplitude = 1.0f;
    float              frequency = 1.0f;
    float              y_offset  = 0.0f;

    explicit AnimatedWave(std::size_t n_points) : x(n_points), y(n_points)
    {
        for (std::size_t i = 0; i < n_points; ++i)
            x[i] = static_cast<float>(i) / static_cast<float>(n_points - 1) * 10.0f;
        set_time(0.0f);
    }

    // Every parameter completes whole cycles in LOOP_SECONDS, so the loop has no jump.
    void set_time(float t)
    {
        const float cycle = TWO_PI * t / LOOP_SECONDS;

        phase     = 2.0f * cycle;
        amplitude = 1.5f + 0.5f * std::sin(cycle);
        frequency = 1.0f + 0.25f * std::sin(cycle);
        y_offset  = 0.5f * std::sin(2.0f * cycle);

        for (std::size_t i = 0; i < x.size(); ++i)
            y[i] = amplitude * std::sin(frequency * x[i] + phase) + y_offset;
    }
};
}   // namespace

int main()
{
    spectra::App app;
    auto&        fig = app.figure({.width = 1400, .height = 900});
    auto&        ax  = fig.subplot(1, 1, 1);

    AnimatedWave wave(200);
    auto&        line = ax.line(wave.x, wave.y).label("Animated Wave");
    line.color(spectra::rgb(0.2f, 0.8f, 1.0f)).width(3.0f);

    // Static reference line
    std::vector<float> ref_x = {0.0f, 10.0f};
    std::vector<float> ref_y = {0.0f, 0.0f};
    ax.line(ref_x, ref_y).label("Reference").color(spectra::rgb(0.5f, 0.5f, 0.5f)).width(1.0f);

    ax.title("Advanced Animation Demo");
    ax.xlabel("X");
    ax.ylabel("Value");
    ax.grid(true);
    ax.xlim(0.0f, 10.0f);
    ax.ylim(-3.0f, 3.0f);
    fig.legend().visible = true;

    fig.animate()
        .fps(60)
        .duration(LOOP_SECONDS)
        .loop(true)
        .on_frame(
            [&](spectra::Frame& frame)
            {
                wave.set_time(frame.elapsed_seconds());
                line.set_y(wave.y);
            })
        .play();

    std::cout << "=== Advanced Animation Demo ===\n"
                 "The wave's phase, amplitude, frequency and offset are animated in an "
                 "8 second loop.\n\n"
                 "  Space  Play / pause\n"
                 "  [ / ]  Step back / forward\n"
                 "  T      Show the timeline (drag the playhead to scrub)\n";

    app.run();
    return 0;
}
