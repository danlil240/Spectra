#pragma once

#include <algorithm>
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
// commit() applies the operations in the order they were queued, so a
// thread-safe series ends up like one that is changed directly.  Replacing both
// x and y drops what was queued before.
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
        mutate([&]() { queue_replace(X, std::vector<float>(x.begin(), x.end()), {}); });
    }

    void replace_y(std::span<const float> y)
    {
        mutate([&]() { queue_replace(Y, std::vector<float>(y.begin(), y.end()), {}); });
    }

    // Both axes in one step: a commit never sees one without the other.
    void replace(std::span<const float> x, std::span<const float> y)
    {
        mutate(
            [&]()
            {
                queue_replace(X, std::vector<float>(x.begin(), x.end()), {});
                queue_replace(Y, std::vector<float>(y.begin(), y.end()), {});
            });
    }

    // Full replace from the double-precision setters: the data are relative to
    // `offset`, which is applied together with them at commit so the series
    // never pairs new data with an old offset.
    void replace_x(std::vector<double>&& x, double offset)
    {
        mutate([&]() { queue_replace(X, std::move(x), offset); });
    }

    void replace_y(std::vector<double>&& y, double offset)
    {
        mutate([&]() { queue_replace(Y, std::move(y), offset); });
    }

    // Full replace with values as the series stores them; its offsets stay.
    void replace_stored(std::vector<double>&& x, std::vector<double>&& y)
    {
        mutate(
            [&]()
            {
                steps_.clear();
                appends_.clear();
                steps_.push_back(Replace{X, std::move(x), {}});
                steps_.push_back(Replace{Y, std::move(y), {}});
            });
    }

    void append(float x, float y) { append_stored(x, y); }

    // Append of values relative to the offsets.
    void append_stored(double x, double y)
    {
        mutate([&]() { queue_append({x, y, false}); });
    }

    // Append of absolute double values (Series::append(double, double)).
    // Made relative to the offsets at commit, where the live ones are known.
    void append_f64(double x, double y)
    {
        mutate([&]() { queue_append({x, y, true}); });
    }

    // The points (x[i], y[i]) in one step; doubles are absolute values.
    template <typename T>
    void append_batch(std::span<const T> x, std::span<const T> y)
    {
        mutate(
            [&]()
            {
                for (size_t i = 0; i < std::min(x.size(), y.size()); ++i)
                    queue_append({x[i], y[i], std::is_same_v<T, double>});
            });
    }

    // A float threshold is a stored value, a double one a logical x value
    // (offset included), resolved against the live x offset at commit.
    void erase_before(float threshold)
    {
        mutate([&]() { steps_.push_back(Erase{true, threshold}); });
    }
    void erase_before(double threshold)
    {
        mutate([&]() { steps_.push_back(Erase{true, threshold}); });
    }
    void erase_after(float threshold)
    {
        mutate([&]() { steps_.push_back(Erase{false, threshold}); });
    }
    void erase_after(double threshold)
    {
        mutate([&]() { steps_.push_back(Erase{false, threshold}); });
    }

    void trim_to_max_points(size_t max_points)
    {
        mutate([&]() { steps_.push_back(Trim{max_points}); });
    }

    // ── Consumer methods (main thread only) ──────────────────────────────

    // Apply all pending operations to the samples and offsets of a series.
    // Returns true if any data was modified.
    // Columns: detail::SeriesColumns, or something with the same functions.
    template <typename Columns>
    bool commit(Columns& columns, double& x_offset, double& y_offset)
    {
        return commit(columns, x_offset, y_offset, [](size_t, size_t, size_t) {});
    }

    // Calls erased(points before, first one removed, how many) after each step
    // that removed points, for what the series keeps per point besides x and y.
    template <typename Columns, typename Erased>
    bool commit(Columns& columns, double& x_offset, double& y_offset, Erased&& erased)
    {
        SpinLockGuard guard(lock_);

        if (!has_pending_.load(std::memory_order_relaxed))
            return false;

        bool   changed  = false;
        size_t appended = 0;
        for (const Step& step : steps_)
        {
            if (const auto* replace = std::get_if<Replace>(&step))
            {
                apply(*replace, columns, replace->axis == X ? x_offset : y_offset);
                changed = true;
            }
            else if (const auto* run = std::get_if<Appends>(&step))
            {
                // The first absolute one into an empty axis without an origin
                // picks it (same rule as the non-pending path).
                for (const size_t end = appended + run->count; appended < end; ++appended)
                {
                    const PendingAppend& a = appends_[appended];
                    if (a.absolute)
                        columns.append_absolute(a.x, a.y, x_offset, y_offset);
                    else
                        columns.append(a.x, a.y);
                }
                changed = true;
            }
            else if (const auto* erase = std::get_if<Erase>(&step))
            {
                const size_t had     = columns.point_count();
                const size_t removed = apply(*erase, columns, x_offset);
                if (removed > 0)
                    erased(had, erase->before ? 0 : had - removed, removed);
                changed |= removed > 0;
            }
            else
            {
                const size_t had     = columns.point_count();
                const size_t removed = columns.trim(std::get<Trim>(step).max_points);
                if (removed > 0)
                    erased(had, 0, removed);
                changed |= removed > 0;
            }
        }
        steps_.clear();
        appends_.clear();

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

    enum Axis
    {
        X,
        Y
    };
    struct Replace
    {
        Axis                  axis;
        Samples               samples;
        std::optional<double> offset;   // of the axis from now on; none: it stays
    };
    struct Appends   // the next ones of appends_
    {
        size_t count;
    };
    struct Erase
    {
        bool      before;
        Threshold threshold;
    };
    struct Trim
    {
        size_t max_points;
    };
    using Step = std::variant<Replace, Appends, Erase, Trim>;

    // Float values widen losslessly, and the column stores them as floats again;
    // `absolute` marks append_f64().
    struct PendingAppend
    {
        double x;
        double y;
        bool   absolute;
    };

    // The queue_*() functions run under the lock.

    void queue_append(PendingAppend point)
    {
        appends_.push_back(point);
        if (!steps_.empty() && std::holds_alternative<Appends>(steps_.back()))
            ++std::get<Appends>(steps_.back()).count;
        else
            steps_.push_back(Appends{1});
    }

    void queue_replace(Axis axis, Samples&& samples, std::optional<double> offset)
    {
        // The latest step, or the one before, may be a replacement of the same
        // axis that nothing has used, and one of the other axis.
        bool other = false;
        for (size_t i = steps_.size(); i > 0; --i)
        {
            auto* replace = std::get_if<Replace>(&steps_[i - 1]);
            if (!replace)
                break;
            if (replace->axis == axis)
            {
                offset = offset ? offset : replace->offset;
                steps_.erase(steps_.begin() + static_cast<std::ptrdiff_t>(i - 1));
            }
            else
            {
                other = true;
            }
        }
        if (other)   // both axes are new: only an offset outlives the older steps
        {
            Replace last = std::get<Replace>(std::move(steps_.back()));
            for (size_t i = steps_.size() - 1; i > 0; --i)
            {
                if (const auto* old = std::get_if<Replace>(&steps_[i - 1]))
                {
                    auto& kept = old->axis == axis ? offset : last.offset;
                    kept       = kept ? kept : old->offset;
                }
            }
            steps_.clear();
            appends_.clear();
            steps_.push_back(std::move(last));
        }
        steps_.push_back(Replace{axis, std::move(samples), offset});
    }

    template <typename Columns>
    static void apply(const Replace& step, Columns& columns, double& offset)
    {
        const bool x = step.axis == X;
        if (std::holds_alternative<std::vector<float>>(step.samples))
            x ? columns.drop_picked_x(offset) : columns.drop_picked_y(offset);
        std::visit([&](const auto& v)
                   { x ? columns.set_x(std::span(v)) : columns.set_y(std::span(v)); },
                   step.samples);
        offset = step.offset.value_or(offset);
    }

    template <typename Columns>
    static size_t apply(const Erase& step, Columns& columns, double x_offset)
    {
        return std::visit(
            [&](auto threshold)
            {
                if constexpr (std::is_same_v<decltype(threshold), double>)
                    threshold -= x_offset;
                return step.before ? columns.erase_before(threshold)
                                   : columns.erase_after(threshold);
            },
            step.threshold);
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

    std::vector<Step>          steps_;
    std::vector<PendingAppend> appends_;   // those of every Appends step, in order

    // Wake callback, or null.
    std::shared_ptr<const std::function<void()>> wake_fn_;
};

}   // namespace spectra
