#pragma once

// filter_dialog.hpp — Transforms > Filter > Moving Average... and the others: the
// window or the frequency of a filter, with a preview over what the plot shows.

#ifdef SPECTRA_USE_IMGUI

    #include <cstddef>
    #include <cstdint>
    #include <functional>
    #include <string>
    #include <vector>

    #include "data/filters.hpp"
    #include "ui/commands/series_transform.hpp"

namespace spectra
{

class FilterDialog
{
   public:
    struct Host
    {
        // What the Transforms menu would work on now.
        std::function<SeriesTransformTargets()> targets;
        // Selects these series.
        std::function<void(const std::vector<SeriesTransformTarget>&)> select;
        // Applies the filter as one undo step; what is wrong, or "".
        std::function<std::string(const std::vector<SeriesTransformTarget>&,
                                  const data::FilterSettings&)>
            apply;
        // Where the result goes and the unit of x, shared with the other transforms.
        std::function<SeriesTransformMode()>     output;
        std::function<void(SeriesTransformMode)> set_output;
        std::function<SpectrumTimeUnit()>        time_unit;
        std::function<void(SpectrumTimeUnit)>    set_time_unit;
    };
    void set_host(Host host) { host_ = std::move(host); }

    void open(data::FilterKind kind);
    void close();
    bool is_open() const { return open_; }

    // Once per ImGui frame.
    void draw();

    // The filter as it is applied: a window in samples has one in the middle.
    data::FilterSettings settings() const;
    void                 set_settings(const data::FilterSettings& settings);
    // Numbers that suit a sample every `step` seconds, but for a frequency that was typed.
    void choose_defaults(double step);

    // The filter on what the plot shows of one series.
    struct Preview
    {
        std::vector<double> x;   // in the unit of the axis, from its first sample
        std::vector<double> source;
        std::vector<double> result;
        std::string         problem;           // why there is no result
        double              step    = 0.0;     // the usual time between samples in seconds
        std::size_t         visible = 0;       // samples in view
        bool                longer  = false;   // the first ones of them only

        static constexpr std::size_t MAX_SAMPLES = 200000;
    };
    // Computed again when what it depends on changed; at most four times a second when only
    // the data or the view did.
    const Preview& shown_preview(const SeriesTransformTarget& target, double now);

    // What the Apply button does; false when nothing was applied.
    bool apply();

   private:
    Preview make_preview(const SeriesTransformTarget& target, double seconds_per_x) const;
    double& typed_frequency();
    void    draw_parameters(const Preview& preview);
    void    draw_targets(const SeriesTransformTargets& targets);
    void    draw_preview(const Preview& preview);

    Host                 host_;
    bool                 open_  = false;
    bool                 focus_ = false;   // opened, or asked for again
    data::FilterSettings settings_;
    bool                 choose_defaults_ = false;   // when the sampling rate is known
    // What the user typed, kept for the next time; 0 = nothing yet.
    double      typed_cutoff_ = 0.0;
    double      typed_stop_   = 0.0;
    std::string problem_;     // of the last Apply
    std::size_t shown_ = 0;   // the target in the preview, of several

    Preview              preview_;
    data::FilterSettings preview_settings_;
    std::vector<double>  preview_key_;    // the series, its unit
    std::vector<double>  preview_view_;   // its data, the view
    double               preview_time_ = -1.0;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
