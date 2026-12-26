#pragma once

#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

/// @brief One band of a StateSeries: the state from @p begin to @p end, relative to
/// Series::x_offset().
struct StateRun
{
    double begin = 0.0;
    double end   = 0.0;
    int    state = 0;   ///< index into StateSeries::state_names()

    bool operator==(const StateRun&) const = default;
};

/// @brief States over time (OK, WARN, FAULT; IDLE, RUN; a mode number), drawn as a
/// strip of coloured bands.
///
/// Every sample has an x and the name of a state, or none.  A state holds from its
/// sample to the next one; a sample without a state ends it and leaves a gap.  Strips
/// take no part in the y axis: they stand at the bottom of the plot, one row per
/// series, or fill the plot when there is nothing else in it.
///
/// The same name has the same colour in every strip; the colours follow the theme's
/// data palette.
class StateSeries final : public Series
{
   public:
    /// Result of state_at() and find_state() for none.
    static constexpr int NO_STATE = -1;
    /// The app offers to draw a column as states up to this many different values.
    static constexpr std::size_t MAX_PLOTTED_STATES = 64;

    StateSeries() = default;
    /// @brief Construct from x values and a state name for each ("" = none).
    StateSeries(std::span<const double> x, std::span<const std::string> states);

    StateSeries(const StateSeries& other);
    StateSeries& operator=(const StateSeries& other);

    /// @brief Replace the samples: x values and a state name for each ("" = none).
    StateSeries& set_data(std::span<const double> x, std::span<const std::string> states);
    /// @brief Replace the samples: x values, for each an index into @p names, and the
    /// names.  An index that is no whole number of a name (such as NaN) is no state.
    StateSeries& set_data(std::span<const double>  x,
                          std::span<const double>  indices,
                          std::vector<std::string> names);

    /// @brief Append a sample ("" = no state).
    void append_state(double x, std::string_view state);

    /// @brief The different states, in the order they were given.
    const std::vector<std::string>& state_names() const { return names_; }
    /// @brief Index of the state called @p name, or NO_STATE.
    int find_state(std::string_view name) const;

    std::size_t point_count() const;
    /// @brief x of a sample, relative to x_offset().  @p index must be below point_count().
    double x_at(std::size_t index) const;
    /// @brief The state of a sample, an index into state_names(), or NO_STATE.
    int state_at(std::size_t index) const;
    /// @brief The name of the state of a sample, "" for none.
    const std::string& name_at(std::size_t index) const;

    /// @brief The bands, in ascending x: samples in a row with the same state are one.
    /// The last one ends at the last sample.  Valid until the series changes.
    std::span<const StateRun> runs() const;
    /// @brief The band at @p x (absolute, x_offset() included), or null.
    const StateRun* run_at(double x) const;

    /// @brief Colour of a state as resolved at the last draw.
    const Color& state_color(std::size_t state) const;
    /// @brief Palette slot of every state; see state_color().
    std::span<const std::uint32_t> state_slots() const { return slots_; }
    /// @brief Set the resolved colour of every state (by the renderer).
    void resolve_state_colors(std::span<const Color> colors);

    /// The sample store, for Spectra's own readers (src/core/series_columns.hpp):
    /// y is the index of the state, NaN for none.
    const detail::SeriesColumns& columns() const { return *columns_; }

    using Series::label;
    using Series::opacity;
    StateSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    StateSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }

    /// Append a number as a state: whole numbers are called as written ("3").
    using Series::append;
    void append(float x, float y) override;

    using Series::erase_before;
    std::size_t erase_before(float x_threshold) override;
    using Series::erase_after;
    std::size_t erase_after(float x_threshold) override;
    std::size_t trim_to_max_points(std::size_t max_points) override;
    std::size_t memory_bytes() const override;

   protected:
    void        append_f64(double x, double y) override;
    std::size_t erase_before_f64(double x_threshold) override;
    std::size_t erase_after_f64(double x_threshold) override;

   private:
    friend struct detail::StoredSamples;

    void        set_names(std::vector<std::string> names, std::span<const std::uint32_t> slots);
    double      index_of(std::string_view name);   // adds a new one; NaN for ""
    std::size_t erased(std::size_t count);
    void        update_runs() const;

    detail::SeriesColumnsPtr   columns_;
    std::vector<std::string>   names_;
    std::vector<std::uint32_t> slots_;    // one per name
    std::vector<Color>         colors_;   // one per name

    // runs(): of the samples up to stream index runs_end_.
    mutable std::mutex            runs_mutex_;
    mutable std::vector<StateRun> runs_;
    mutable std::uint64_t         runs_edition_ = 0;
    mutable std::uint64_t         runs_begin_   = 0;
    mutable std::uint64_t         runs_end_     = 0;
    mutable bool                  runs_open_    = false;   // the last sample has a state
};

}   // namespace spectra
