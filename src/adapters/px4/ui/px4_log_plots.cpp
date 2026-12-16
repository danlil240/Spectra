#include "adapters/px4/ui/px4_log_plots.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <cmath>

#include "adapters/px4/logs/px4_instances.hpp"
#include "adapters/px4/logs/px4_plot_kinds.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "math/spectrum_view.hpp"

namespace spectra::px4
{

// ─── Timeline decorations ────────────────────────────────────────────────

void style_timeline_decor(Series& s, int color_slot, const std::string& label)
{
    s.set_auto_color_index(color_slot);   // resolved against the theme at draw time
    s.label(label);
    s.set_excluded_from_autoscale(true);
    s.set_show_in_legend(false);
    s.set_reference_line(true);
}

Series* add_mode_band(Axes&              ax,
                      double             t0,
                      double             t1,
                      int                color_slot,
                      const std::string& label,
                      float              opacity)
{
    const AxisLimits  yl   = ax.y_limits();
    const Px4BandRect r    = px4_band_rect(t0, t1, yl.min, yl.max);
    auto&             band = ax.band(r.x, r.lower, r.upper);
    band.fill_opacity(opacity);
    band.show_edges(false);
    style_timeline_decor(band, color_slot, label);
    return &band;
}

Series* add_event_line(Axes& ax, double t, int color_slot, const std::string& label)
{
    auto& line = ax.vline(t, "--");
    line.opacity(kEventLineOpacity);
    style_timeline_decor(line, color_slot, label);
    return &line;
}

std::vector<Series*> add_timeline(Axes&              ax,
                                  const Px4Timeline& timeline,
                                  bool               modes,
                                  bool               events,
                                  double             offset)
{
    std::vector<Series*> added;
    if (modes)
        for (const Px4ModeSpan& span : timeline.spans)
            added.push_back(add_mode_band(ax,
                                          span.t0 - offset,
                                          span.t1 - offset,
                                          px4_mode_color_slot(span.nav_state),
                                          span.name));
    if (events)
        for (const Px4Event& ev : timeline.events)
            added.push_back(
                add_event_line(ax, ev.t - offset, px4_event_color_slot(ev.kind), ev.text));
    return added;
}

void remove_series_from(Axes& ax, std::vector<Series*>& series)
{
    for (Series* s : series)
    {
        const auto& sv = ax.series();
        for (size_t j = 0; j < sv.size(); ++j)
            if (sv[j].get() == s)
            {
                ax.remove_series(j);
                break;
            }
    }
    series.clear();
}

bool axes_hold(const Axes& ax, const Series* s)
{
    for (const auto& sp : ax.series())
        if (sp.get() == s)
            return true;
    if (const Axes* twin = ax.twin())
        for (const auto& sp : twin->series())
            if (sp.get() == s)
                return true;
    return false;
}

void refit_mode_bands(Axes& ax, std::span<Series* const> series)
{
    const AxisLimits yl = ax.y_limits();
    for (Series* s : series)
    {
        // A decoration removed by hand (Inspector) is freed: compare the
        // pointer before touching the object.
        if (!axes_hold(ax, s))
            continue;
        auto* band = dynamic_cast<BandSeries*>(s);
        if (!band || band->sample_count() != 2)
            continue;
        if (!px4_band_needs_update(static_cast<double>(band->lower_values()[0]),
                                   static_cast<double>(band->upper_values()[0]),
                                   yl.min,
                                   yl.max))
            continue;
        const Px4BandRect r = px4_band_rect(static_cast<double>(band->x_values()[0]),
                                            static_cast<double>(band->x_values()[1]),
                                            yl.min,
                                            yl.max);
        band->set_data(r.x, r.lower, r.upper);
    }
}

// ─── Fields ──────────────────────────────────────────────────────────────

LineSeries* plot_px4_field(Axes&               ax,
                           const Px4LogFields& log,
                           const std::string&  topic,
                           const std::string&  path,
                           uint8_t             multi_id,
                           std::string&        error,
                           const std::string&  label,
                           float               scale)
{
    std::vector<double> times;
    std::vector<float>  values;
    if (!log.read(topic, path, -1, multi_id, times, values) || times.empty())
    {
        error = "No samples for " + px4_default_field_label(topic, path, multi_id);
        return nullptr;
    }
    if (scale != 1.0f)
        for (float& v : values)
            v *= scale;
    auto& line = ax.line();
    line.set_x(std::span<const double>(times));
    line.set_y(std::span<const float>(values));
    line.label(label.empty() ? px4_default_field_label(topic, path, multi_id) : label);
    return &line;
}

std::pair<int, int> px4_auto_plot_grid(int n)
{
    if (n <= 3)
        return {std::max(1, n), 1};
    // Tile into columns so each plot keeps a usable height instead of stacking
    // every group into one column that overflows the canvas.  Two columns up to
    // eight groups: a third column leaves no room for the legends beside the
    // plots, so a seventh subplot moved every legend inside, over the curves
    // (QA S7-15).  Rows stay at four or fewer up to twelve groups.
    const int cols = n <= 8 ? 2 : 3;
    const int rows = (n + cols - 1) / cols;
    return {rows, cols};
}

// ─── Presets ─────────────────────────────────────────────────────────────

namespace
{

struct FieldData
{
    const AutoPlotField* field{nullptr};
    std::vector<double>  times;
    std::vector<float>   values;
};

void draw_time_group(Axes&                   ax,
                     const SubplotGroup&     group,
                     std::vector<FieldData>& data,
                     Px4PresetPlot&          out)
{
    for (FieldData& d : data)
    {
        const AutoPlotField& f      = *d.field;
        Axes&                target = f.right_axis ? ax.twinx() : ax;
        auto&                line   = target.line();
        line.set_x(std::span<const double>(d.times));
        line.set_y(std::span<const float>(d.values));
        line.label(f.label);
        out.fields.push_back({&line, f.topic, f.key().path(), f.multi_id});
    }
    ax.xlabel("Time (s)");
    if (!group.ylabel.empty())
        ax.ylabel(group.ylabel);
    if (Axes* twin = ax.twin())
    {
        if (!group.ylabel_right.empty())
            twin->ylabel(group.ylabel_right);
        twin->auto_fit();
    }
    out.time_axes.push_back(&ax);
}

void draw_spectrum_group(Axes& ax, std::vector<FieldData>& data, Px4PresetPlot& out)
{
    for (FieldData& d : data)
    {
        SpectrumSeries sp = spectrum_series(d.times, d.values);
        if (!sp.ok())
        {
            out.warnings.push_back("No spectrum for " + d.field->label + ": " + sp.error);
            continue;
        }
        auto& line = ax.line();
        line.set_x(std::span<const double>(sp.frequency_hz));
        line.set_y(std::span<const float>(sp.db));
        line.label(d.field->label);
    }
    ax.xlabel("Frequency [Hz]");
    ax.ylabel("PSD [dB]");
}

void draw_spectrogram_group(Axes& ax, std::vector<FieldData>& data, Px4PresetPlot& out)
{
    // One image per subplot: the first field.
    if (data.empty())
        return;
    const FieldData&       d   = data.front();
    const SpectrogramImage img = spectrogram_image(d.times, d.values);
    if (!img.ok())
    {
        out.warnings.push_back("No spectrogram for " + d.field->label + ": " + img.error);
        return;
    }
    auto& image = ax.imshow(img.db, img.cols, img.rows);
    image.extent(img.t0, img.t1, img.f0, img.f1);
    image.colormap_range(img.db_min, img.db_max);
    image.label(d.field->label + " [dB]");
    image.set_show_in_legend(false);
    ax.show_colorbar(true);
    ax.xlabel("Time (s)");
    ax.ylabel("Frequency [Hz]");
}

void draw_trajectory_group(Axes& ax, const SubplotGroup& group, std::vector<FieldData>& data)
{
    // Fields come in pairs: X then Y; an odd leftover is ignored.
    for (size_t i = 0; i + 1 < data.size(); i += 2)
    {
        const TrajectorySeries tr =
            trajectory_series(data[i].times, data[i].values, data[i + 1].times, data[i + 1].values);
        if (tr.x.empty())
            continue;
        auto& line = ax.line();
        line.set_x(std::span<const double>(tr.x));
        line.set_y(std::span<const float>(tr.y));
        line.label(data[i + 1].field->label);
    }
    ax.xlabel(group.xlabel.empty() ? "East [m]" : group.xlabel);
    if (!group.ylabel.empty())
        ax.ylabel(group.ylabel);
}

}   // namespace

Px4PresetPlot plot_px4_preset(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              const Px4LogFields&       log)
{
    Px4PresetPlot out;

    size_t wanted = 0;
    for (const auto& g : groups)
        wanted += g.fields.size();
    resolve_preset_fields(
        groups,
        [&log](const std::string& topic, uint8_t multi_id, const std::string& path)
        { return log.has_field(topic, multi_id, path); },
        /*drop_missing=*/true,
        {},
        [&log](const std::string& topic) { return log.best_instance(topic); });

    // Read every field first: a group whose fields all fail to read is not drawn.
    std::vector<std::pair<const SubplotGroup*, std::vector<FieldData>>> drawn;
    size_t                                                              kept = 0;
    for (const SubplotGroup& g : groups)
    {
        std::vector<FieldData> data;
        for (const AutoPlotField& f : g.fields)
        {
            if (f.live || f.log_id != 0)   // no live feed and no comparison log here
                continue;
            FieldData d;
            d.field = &f;
            if (!log.read(f.topic, f.field, f.array_idx, f.multi_id, d.times, d.values)
                || d.times.empty())
                continue;
            if (f.scale != 1.0f)
                for (float& v : d.values)
                    v *= f.scale;
            data.push_back(std::move(d));
        }
        kept += data.size();
        if (!data.empty())
            drawn.emplace_back(&g, std::move(data));
    }
    out.missing = wanted > kept ? wanted - kept : 0;
    out.groups  = drawn.size();
    if (drawn.empty())
        return out;

    const auto [rows, cols] = px4_auto_plot_grid(static_cast<int>(drawn.size()));
    for (size_t i = 0; i < drawn.size(); ++i)
    {
        const SubplotGroup&     group = *drawn[i].first;
        std::vector<FieldData>& data  = drawn[i].second;
        Axes&                   ax    = figure.subplot(rows, cols, static_cast<int>(i) + 1);
        ax.title(group.title);
        ax.grid(true);
        switch (group.kind)
        {
            case SubplotKind::Time:
                draw_time_group(ax, group, data, out);
                break;
            case SubplotKind::Spectrum:
                draw_spectrum_group(ax, data, out);
                break;
            case SubplotKind::Spectrogram:
                draw_spectrogram_group(ax, data, out);
                break;
            case SubplotKind::Trajectory:
                draw_trajectory_group(ax, group, data);
                break;
        }
        ax.auto_fit();
    }
    // The time subplots pan and zoom together; the others keep their own X axis.
    for (size_t i = 1; i < out.time_axes.size(); ++i)
        out.time_axes[i]->sharex(*out.time_axes.front());
    return out;
}

// ─── Navigation ──────────────────────────────────────────────────────────

void center_axes_on(std::span<Axes* const> axes, double t)
{
    for (Axes* ax : axes)
    {
        if (!ax)
            continue;
        const AxisLimits xl   = ax->x_limits();
        const double     half = 0.5 * (xl.max - xl.min);
        if (!(half > 0.0) || !std::isfinite(half))
            continue;
        ax->xlim(t - half, t + half);
    }
}

}   // namespace spectra::px4
