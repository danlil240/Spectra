#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "series_columns.hpp"
#include "spinlock.hpp"

namespace spectra
{

// ═══════════════════════════════════════════════════════════════════════════════
// PendingSeriesData — accumulates background-thread mutations for a Series.
//
// Background (producer) threads call replace_x/y(), append(), erase_before(),
// erase_after(), trim_to_max_points()
// under a lightweight spinlock.  The main (consumer) thread calls commit()
// at frame boundary to apply all pending operations to the series' samples.
//
// Operation ordering within a single commit:
//   1. Full replace (set_x / set_y) — if pending, moves replacement into live
//   2. Erase-before — removes points below threshold
//   3. Erase-after — removes points above threshold
//   4. Append — appends accumulated points
//   5. Trim-to-max — drops oldest points when count exceeds cap
//
// This ordering ensures that a full replace followed by appends within the
// same frame produces the expected result.
//
// Thread safety:
//   - All mutating producer methods (replace_x/y, append, erase_before) are
//     safe to call concurrently from any thread.
//   - commit() must be called from a single thread (the main/render thread).
//   - has_pending() is a lock-free atomic check.
// ═══════════════════════════════════════════════════════════════════════════════

class PendingSeriesData
{
   public:
    PendingSeriesData()  = default;
    ~PendingSeriesData() = default;

    PendingSeriesData(const PendingSeriesData&)            = delete;
    PendingSeriesData& operator=(const PendingSeriesData&) = delete;

    // ── Producer methods (any thread) ────────────────────────────────────

    void replace_x(std::span<const float> x)
    {
        mutate([&]() { pending_x_.emplace(std::vector<float>(x.begin(), x.end())); });
    }

    void replace_y(std::span<const float> y)
    {
        mutate([&]() { pending_y_.emplace(std::vector<float>(y.begin(), y.end())); });
    }

    // Full replace from the double-precision setters: the data are relative to
    // `offset`, which is applied together with them at commit so the series
    // never pairs new data with an old offset.
    void replace_x(std::vector<double>&& x, double offset)
    {
        mutate(
            [&]()
            {
                pending_x_        = std::move(x);
                pending_x_offset_ = offset;
            });
    }

    void replace_y(std::vector<double>&& y, double offset)
    {
        mutate(
            [&]()
            {
                pending_y_        = std::move(y);
                pending_y_offset_ = offset;
            });
    }

    // Full replace with values as the series stores them; its offsets stay.
    void replace_stored(std::vector<double>&& x, std::vector<double>&& y)
    {
        mutate(
            [&]()
            {
                pending_x_ = std::move(x);
                pending_y_ = std::move(y);
                pending_x_offset_.reset();
                pending_y_offset_.reset();
            });
    }

    void append(float x, float y) { append_stored(x, y); }

    // Append of values relative to the offsets.
    void append_stored(double x, double y)
    {
        mutate([&]() { appends_.push_back({x, y, false}); });
    }

    // Append of absolute double values (Series::append(double, double)).
    // Made relative to the offsets at commit, where the live ones are known.
    void append_f64(double x, double y)
    {
        mutate([&]() { appends_.push_back({x, y, true}); });
    }

    // A float threshold is a stored value, a double one a logical x value
    // (offset included), resolved against the live x offset at commit.
    void erase_before(float threshold) { queue_erase(erase_before_, threshold); }
    void erase_before(double threshold) { queue_erase(erase_before_, threshold); }
    void erase_after(float threshold) { queue_erase(erase_after_, threshold); }
    void erase_after(double threshold) { queue_erase(erase_after_, threshold); }

    void trim_to_max_points(size_t max_points)
    {
        mutate([&]() { trim_max_points_ = max_points; });
    }

    // ── Consumer methods (main thread only) ──────────────────────────────

    // Apply all pending operations to the samples and offsets of a series.
    // Returns true if any data was modified.
    bool commit(detail::SeriesColumns& columns, double& x_offset, double& y_offset)
    {
        SpinLockGuard guard(lock_);

        if (!has_pending_.load(std::memory_order_relaxed))
            return false;

        bool changed = false;

        // 1. Full replace, with the offset the new data came with.
        if (pending_x_)
        {
            if (std::holds_alternative<std::vector<float>>(*pending_x_))
                columns.drop_picked_x(x_offset);
            std::visit([&](const auto& x) { columns.set_x(std::span(x)); }, *pending_x_);
            changed = true;
        }
        if (pending_y_)
        {
            if (std::holds_alternative<std::vector<float>>(*pending_y_))
                columns.drop_picked_y(y_offset);
            std::visit([&](const auto& y) { columns.set_y(std::span(y)); }, *pending_y_);
            changed = true;
        }
        x_offset = pending_x_offset_.value_or(x_offset);
        y_offset = pending_y_offset_.value_or(y_offset);
        pending_x_.reset();
        pending_y_.reset();
        pending_x_offset_.reset();
        pending_y_offset_.reset();

        // 2. and 3. Erase, by the x offset in effect after the replace.
        const auto stored = [x_offset](auto threshold)
        {
            if constexpr (std::is_same_v<decltype(threshold), double>)
                return threshold - x_offset;
            else
                return threshold;
        };
        if (erase_before_)
            changed |=
                std::visit([&](auto t) { return columns.erase_before(stored(t)); }, *erase_before_)
                > 0;
        if (erase_after_)
            changed |=
                std::visit([&](auto t) { return columns.erase_after(stored(t)); }, *erase_after_)
                > 0;
        erase_before_.reset();
        erase_after_.reset();

        // 4. Append accumulated points.  The first absolute one into an empty
        // axis without an origin picks it (same rule as the non-pending path).
        for (const PendingAppend& a : appends_)
        {
            if (a.absolute)
                columns.append_absolute(a.x, a.y, x_offset, y_offset);
            else
                columns.append(a.x, a.y);
            changed = true;
        }
        appends_.clear();

        // 5. Trim oldest points when over cap (FIFO for streaming plots).
        if (trim_max_points_)
            changed |= columns.trim(*trim_max_points_) > 0;
        trim_max_points_.reset();

        has_pending_.store(false, std::memory_order_relaxed);
        return changed;
    }

    // Lock-free check: are there pending operations?
    bool has_pending() const noexcept { return has_pending_.load(std::memory_order_acquire); }

    // ── Wake callback ────────────────────────────────────────────────────

    // Set a callback invoked (once) when has_pending transitions false→true,
    // on the producer's thread and without the lock held.  Useful for waking
    // an idle render loop via glfwPostEmptyEvent().
    void set_wake_fn(std::function<void()> fn)
    {
        auto shared = fn ? std::make_shared<const std::function<void()>>(std::move(fn)) : nullptr;
        SpinLockGuard guard(lock_);
        wake_fn_.swap(shared);
    }
    bool has_wake_fn() const
    {
        SpinLockGuard guard(lock_);
        return wake_fn_ != nullptr;
    }

   private:
    using Samples   = std::variant<std::vector<float>, std::vector<double>>;
    using Threshold = std::variant<float, double>;

    void queue_erase(std::optional<Threshold>& erase, Threshold threshold)
    {
        mutate([&]() { erase = threshold; });
    }

    // Queues an operation under the lock.  The wake callback runs after it is
    // released: it may take a while (a system call), and commit() and the other
    // producers would spin for as long.
    template <typename Op>
    void mutate(Op&& op)
    {
        std::shared_ptr<const std::function<void()>> wake;
        {
            SpinLockGuard guard(lock_);
            op();
            // Transition false→true: invoke wake callback.
            if (!has_pending_.exchange(true, std::memory_order_release))
                wake = wake_fn_;
        }
        if (wake)
            (*wake)();
    }

    mutable SpinLock  lock_;
    std::atomic<bool> has_pending_{false};

    // Full-replace buffers.
    std::optional<Samples> pending_x_;
    std::optional<Samples> pending_y_;
    std::optional<double>  pending_x_offset_;
    std::optional<double>  pending_y_offset_;

    // Append accumulator.  Float values widen losslessly, and the column stores
    // them as floats again; `absolute` marks append_f64().
    struct PendingAppend
    {
        double x;
        double y;
        bool   absolute;
    };
    std::vector<PendingAppend> appends_;

    std::optional<Threshold> erase_before_;
    std::optional<Threshold> erase_after_;
    std::optional<size_t>    trim_max_points_;

    // Wake callback, or null.
    std::shared_ptr<const std::function<void()>> wake_fn_;
};

}   // namespace spectra
