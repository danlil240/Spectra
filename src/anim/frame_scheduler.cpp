#include <algorithm>
#include "frame_scheduler.hpp"

#include <spectra/logger.hpp>
#include <thread>

#include "core/fine_clock.hpp"

namespace spectra
{

FrameScheduler::FrameScheduler(float target_fps, Mode mode) : target_fps_(target_fps), mode_(mode)
{
    reset();
}

void FrameScheduler::set_target_fps(float fps)
{
    if (fps > 0.0f)
    {
        target_fps_ = fps;
    }
}

void FrameScheduler::set_fixed_timestep(float dt)
{
    use_fixed_timestep_ = true;
    fixed_dt_           = dt;
    accumulator_        = 0.0f;
}

void FrameScheduler::clear_fixed_timestep()
{
    use_fixed_timestep_ = false;
    accumulator_        = 0.0f;
}

void FrameScheduler::begin_frame()
{
    frame_start_ = Clock::now();

    if (first_frame_)
    {
        first_frame_       = false;
        start_time_        = frame_start_;
        last_frame_start_  = frame_start_;
        last_frame_end_    = frame_start_;
        frame_.dt          = 0.0f;
        frame_.elapsed_sec = 0.0f;
        frame_.number      = 0;
        return;
    }

    Duration elapsed_since_start = frame_start_ - start_time_;
    Duration dt_duration         = frame_start_ - last_frame_start_;
    last_frame_start_            = frame_start_;

    if (mode_ == Mode::Offline)
    {
        // Video time, not wall-clock time: rendering speed must not change
        // the number of frames or the content of each frame.
        const float fps = target_fps_ > 0.0f ? target_fps_ : 60.0f;
        frame_.number++;
        frame_.dt          = 1.0f / fps;
        frame_.elapsed_sec = static_cast<float>(static_cast<double>(frame_.number) / fps);
        update_stats(static_cast<float>(dt_duration.count()) * 1000.0f);
        return;
    }

    auto raw_dt = static_cast<float>(dt_duration.count());

    // Clamp dt to avoid spiral of death
    if (raw_dt > 0.25f)
    {
        raw_dt = 0.25f;
    }

    if (use_fixed_timestep_)
    {
        accumulator_ += raw_dt;
        frame_.dt = fixed_dt_;
    }
    else
    {
        frame_.dt = raw_dt;
    }

    frame_.elapsed_sec = static_cast<float>(elapsed_since_start.count());
    frame_.number++;

    // Track frame timing stats for hitch detection
    update_stats(raw_dt * 1000.0f);
}

void FrameScheduler::end_frame()
{
    last_frame_end_ = Clock::now();

    if (mode_ == Mode::TargetFPS && target_fps_ > 0.0f)
    {
        const auto target_frame_time = std::chrono::duration_cast<Clock::duration>(
            Duration{1.0 / static_cast<double>(target_fps_)});
        const auto target_frame_end = frame_start_ + target_frame_time;

        if (last_frame_end_ < target_frame_end)
        {
            // Sleep for most of the remaining budget, then yield in the final
            // short window to keep pacing accurate without a CPU-burning spin loop.
            constexpr auto k_final_yield_window = std::chrono::microseconds(250);
            const auto     coarse_wakeup        = target_frame_end - k_final_yield_window;
            if (coarse_wakeup > last_frame_end_)
            {
                // Rounded up, so that a wait below 1 ms has the fine clock too.
                const auto wait =
                    std::chrono::ceil<std::chrono::milliseconds>(coarse_wakeup - last_frame_end_);
                [[maybe_unused]] const FineClock clock(static_cast<int>(wait.count()));
                std::this_thread::sleep_until(coarse_wakeup);
            }

            while (Clock::now() < target_frame_end)
            {
                std::this_thread::yield();
            }
        }

        last_frame_end_ = Clock::now();
    }
    // VSync and Uncapped modes: no waiting here (swapchain present handles VSync)
}

void FrameScheduler::reset()
{
    first_frame_       = true;
    frame_             = Frame{};
    accumulator_       = 0.0f;
    stats_             = FrameStats{};
    last_dt_ms_        = 0.0f;
    max_dt_in_window_  = 0.0f;
    dt_sum_in_window_  = 0.0;
    hitches_in_window_ = 0;
    window_counter_    = 0;
}

void FrameScheduler::update_stats(float dt_ms)
{
    last_dt_ms_ = dt_ms;
    if (dt_ms > max_dt_in_window_)
        max_dt_in_window_ = dt_ms;
    dt_sum_in_window_ += dt_ms;

    // Store sample in circular buffer for actual percentile computation.
    if (window_counter_ < STATS_WINDOW_FRAMES)
        dt_samples_[window_counter_] = dt_ms;
    window_counter_++;

    float target_ms = (target_fps_ > 0.0f) ? (1000.0f / target_fps_) : 16.667f;
    if (dt_ms > target_ms * 2.0f)
    {
        hitches_in_window_++;
        // SPECTRA_LOG_DEBUG("hitch",
        //                   "Frame " + std::to_string(frame_.number)
        //                       + " hitch: " + std::to_string(dt_ms) + "ms"
        //                       + " (target: " + std::to_string(target_ms) + "ms)");
    }

    if (window_counter_ >= STATS_WINDOW_FRAMES)
    {
        stats_.max_frame_time_ms = max_dt_in_window_;
        stats_.avg_frame_time_ms = static_cast<float>(dt_sum_in_window_ / window_counter_);

        // Actual p95: copy to scratch, partial sort, pick 95th percentile.
        size_t n = std::min(window_counter_, static_cast<uint64_t>(STATS_WINDOW_FRAMES));
        std::copy(dt_samples_.begin(), dt_samples_.begin() + n, dt_sorted_.begin());
        auto p95_idx = static_cast<size_t>(n * 95 / 100);
        if (p95_idx >= n)
            p95_idx = n - 1;
        std::nth_element(dt_sorted_.begin(), dt_sorted_.begin() + p95_idx, dt_sorted_.begin() + n);
        stats_.p95_frame_time_ms = dt_sorted_[p95_idx];

        stats_.hitch_count        = hitches_in_window_;
        stats_.window_frame_count = window_counter_;

        if (hitches_in_window_ > 0)
        {
            SPECTRA_LOG_DEBUG("perf",
                              "Stats (" + std::to_string(STATS_WINDOW_FRAMES)
                                  + " frames):" + " avg=" + std::to_string(stats_.avg_frame_time_ms)
                                  + "ms" + " p95=" + std::to_string(stats_.p95_frame_time_ms) + "ms"
                                  + " max=" + std::to_string(stats_.max_frame_time_ms) + "ms"
                                  + " hitches=" + std::to_string(hitches_in_window_));
        }

        max_dt_in_window_  = 0.0f;
        dt_sum_in_window_  = 0.0;
        hitches_in_window_ = 0;
        window_counter_    = 0;
    }
}

}   // namespace spectra
