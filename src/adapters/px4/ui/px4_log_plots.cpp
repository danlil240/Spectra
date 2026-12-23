#include "adapters/px4/ui/px4_log_plots.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <cmath>
#include <format>

#include "adapters/px4/logs/px4_derived.hpp"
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

Series* add_event_line(Axes&              ax,
                       double             t,
                       int                color_slot,
                       const std::string& label,
                       const char*        style)
{
    auto& line = ax.vline(t, style);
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
        for (const Px4Dropout& d : timeline.dropouts)
            added.push_back(add_mode_band(ax,
                                          d.t0 - offset,
                                          d.t1 - offset,
                                          px4_event_color_slot(Px4EventKind::FailsafeOn),
                                          std::format("Dropout {:.0f} ms", (d.t1 - d.t0) * 1e3),
                                          kDropoutOpacity));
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
    const AxisLimits yl   = ax.y_limits();
    const auto&      held = ax.series();
    size_t           next = 0;   // they usually follow each other on the axes
    for (Series* s : series)
    {
        // A decoration removed by hand (Inspector) is freed: compare the
        // pointer before touching the object.
        if (next < held.size() && held[next].get() == s)
            ++next;
        else if (const auto at = std::find_if(held.begin(),
                                              held.end(),
                                              [s](const auto& sp) { return sp.get() == s; });
                 at != held.end())
            next = static_cast<size_t>(at - held.begin()) + 1;
        else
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

void set_field_samples(LineSeries&         line,
                       const Px4LogFields& log,
                       std::vector<double> times,
                       std::vector<double> values,
                       double              full_turn)
{
    break_at_angle_wraps(times, values, std::abs(full_turn));
    if (log.valid())
        px4_break_at_gaps(times, values, px4_dropouts(log.reader()));
    line.set_x(std::span<const double>(times));
    line.set_y(std::span<const double>(values));
}

LineSeries* plot_px4_field(Axes&               ax,
                           const Px4LogFields& log,
                           const std::string&  topic,
                           const std::string&  path,
                           uint8_t             multi_id,
                           std::string&        error,
                           const std::string&  label,
                           double              scale)
{
    std::vector<double> times;
    std::vector<double> values;
    if (!log.read(topic, path, -1, multi_id, times, values) || times.empty())
    {
        error = "No samples for " + px4_default_field_label(topic, path, multi_id);
        return nullptr;
    }
    if (scale != 1.0)
        for (double& v : values)
            v *= scale;
    auto& line = ax.line();
    set_field_samples(line,
                      log,
                      std::move(times),
                      std::move(values),
                      scale * angle_full_turn(topic, path));
    line.label(label.empty() ? px4_default_field_label(topic, path, multi_id) : label);
    return &line;
}

std::pair<int, int> px4_auto_plot_grid(int n)
{
    if (n <= 3)
        return {std::max(1, n), 1};
    // Two columns: a third one leaves no room for the legends beside the plots
    // (QA S7-15).  With more rows than fit the page scrolls.
    return {(n + 1) / 2, 2};
}

// ─── Presets ─────────────────────────────────────────────────────────────

namespace
{

struct FieldData
{
    const AutoPlotField* field{nullptr};
    const Px4LogFields*  log{nullptr};
    std::vector<double>  times;
    std::vector<double>  values;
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
        set_field_samples(line,
                          *d.log,
                          std::move(d.times),
                          std::move(d.values),
                          f.scale * angle_full_turn(f.topic, f.key().path()));
        line.label(f.label);
        out.fields.push_back({&line, f.topic, f.key().path(), f.multi_id, f.log_id, f.scale});
    }
    if (!data.empty())
        ax.xlabel("Time (s)");
    if (!group.ylabel.empty())
        ax.ylabel(group.ylabel);
    if (Axes* twin = ax.twin())
    {
        if (!group.ylabel_right.empty())
            twin->ylabel(group.ylabel_right);
        twin->auto_fit();
    }
    if (!data.empty())
        out.time_axes.push_back(&ax);
}

// The samples of a Spectrum group's range (the whole log when it has none).
void cut_to_range(const SubplotGroup& group, FieldData& d)
{
    if (!group.has_range())
        return;
    const auto   lo   = std::lower_bound(d.times.begin(), d.times.end(), group.range_from);
    const auto   hi   = std::upper_bound(lo, d.times.end(), group.range_to);
    const size_t from = static_cast<size_t>(lo - d.times.begin());
    const size_t to   = static_cast<size_t>(hi - d.times.begin());
    d.times           = std::vector<double>(lo, hi);
    d.values          = std::vector<double>(d.values.begin() + static_cast<std::ptrdiff_t>(from),
                                   d.values.begin() + static_cast<std::ptrdiff_t>(to));
}

void draw_spectrum_group(Axes&                   ax,
                         const SubplotGroup&     group,
                         std::vector<FieldData>& data,
                         Px4PresetPlot&          out)
{
    for (FieldData& d : data)
    {
        cut_to_range(group, d);
        drop_non_finite(d.times, d.values);
        const std::vector<float> values(d.values.begin(), d.values.end());
        SpectrumSeries           sp = spectrum_series(d.times, values);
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
    FieldData& d = data.front();
    drop_non_finite(d.times, d.values);
    const std::vector<float> values(d.values.begin(), d.values.end());
    const SpectrogramImage   img = spectrogram_image(d.times, values);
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
    out.spectrograms.push_back({&image, img.t0, img.t1, img.f0, img.f1, d.field->log_id});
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
        line.set_y(std::span<const double>(tr.y));
        line.label(data[i + 1].field->label);
    }
    ax.xlabel(group.xlabel.empty() ? "East [m]" : group.xlabel);
    if (!group.ylabel.empty())
        ax.ylabel(group.ylabel);
}

// Fields of `groups` the sources hold, settled to the topic and instance to read.
void resolve_groups(std::vector<SubplotGroup>& groups, const Px4PlotSources& src)
{
    const auto holds = [](const Px4LogFields* log) -> HasFieldFn
    {
        return [log](const std::string& topic, uint8_t multi_id, const std::string& path)
        { return log && log->has_field(topic, multi_id, path); };
    };
    const auto best = [](const Px4LogFields* log) -> BestInstanceFn
    {
        return [log](const std::string& topic) -> uint8_t
        { return log ? log->best_instance(topic) : uint8_t{0}; };
    };
    resolve_preset_fields(groups,
                          holds(src.log),
                          /*drop_missing=*/true,
                          holds(src.comparison),
                          best(src.log),
                          best(src.comparison));
}

// Each time field once more, from the comparison log.  Returns how many.
size_t add_comparison_fields(std::vector<SubplotGroup>& groups, const Px4LogFields& comparison)
{
    for (const auto& g : groups)
        for (const auto& f : g.fields)
            if (!f.live && f.log_id == 1)
                return 0;   // the layout says where the comparison log goes
    size_t added = 0;
    for (auto& g : groups)
    {
        if (g.kind != SubplotKind::Time)
            continue;
        std::vector<AutoPlotField> copies;
        for (const auto& f : g.fields)
        {
            if (f.live)
                continue;
            AutoPlotField b = f;
            b.log_id        = 1;
            b.multi_id      = comparison.best_instance(f.topic);
            if (!comparison.has_field(b.topic, b.multi_id, b.key().path()))
                continue;
            b.label = kComparisonPrefix + f.label;
            copies.push_back(std::move(b));
        }
        added += copies.size();
        g.fields.insert(g.fields.end(),
                        std::make_move_iterator(copies.begin()),
                        std::make_move_iterator(copies.end()));
    }
    return added;
}

// The samples of the group's fields.  A field that never has a value (a motor the
// vehicle does not have is NaN) is left out and counted in `blank`.
std::vector<FieldData> read_group(const SubplotGroup&   group,
                                  const Px4PlotSources& src,
                                  size_t&               blank)
{
    std::vector<FieldData> data;
    for (const AutoPlotField& f : group.fields)
    {
        const Px4LogFields* log = f.live ? nullptr : (f.log_id != 0 ? src.comparison : src.log);
        if (!log)
            continue;
        FieldData d;
        d.field = &f;
        d.log   = log;
        if (!log->read(f.topic, f.field, f.array_idx, f.multi_id, d.times, d.values)
            || d.times.empty())
            continue;
        if (group.kind == SubplotKind::Time
            && std::all_of(d.values.begin(),
                           d.values.end(),
                           [](double v) { return std::isnan(v); }))
        {
            ++blank;
            continue;
        }
        if (f.scale != 1.0)
            for (double& v : d.values)
                v *= f.scale;
        data.push_back(std::move(d));
    }
    return data;
}

bool has_live(const SubplotGroup& group, const Px4PlotSources& src)
{
    return src.live
           && std::any_of(group.fields.begin(),
                          group.fields.end(),
                          [](const AutoPlotField& f) { return f.live; });
}

void draw_group(Axes&                   ax,
                const SubplotGroup&     group,
                std::vector<FieldData>& data,
                const Px4PlotSources&   src,
                Px4PresetPlot&          out)
{
    ax.title(group.title);
    ax.grid(true);
    switch (group.kind)
    {
        case SubplotKind::Time:
            draw_time_group(ax, group, data, out);
            break;
        case SubplotKind::Spectrum:
            draw_spectrum_group(ax, group, data, out);
            break;
        case SubplotKind::Spectrogram:
            draw_spectrogram_group(ax, data, out);
            break;
        case SubplotKind::Trajectory:
            draw_trajectory_group(ax, group, data);
            break;
    }
    if (group.kind != SubplotKind::Time)
        out.derived.push_back({&ax, px4_group_keys(group)});
    ax.auto_fit();
    if (src.live)
        for (const AutoPlotField& f : group.fields)
            if (f.live)
                src.live(ax, f);
    ++out.groups;
}

}   // namespace

AutoPlotField px4_field_key(const AutoPlotField& f)
{
    AutoPlotField out;
    out.topic      = f.topic;
    out.field      = f.field;
    out.array_idx  = f.array_idx;
    out.multi_id   = f.multi_id;
    out.log_id     = f.log_id;
    out.label      = f.label;
    out.scale      = f.scale;
    out.live       = f.live;
    out.right_axis = f.right_axis;
    return out;
}

SubplotGroup px4_group_keys(const SubplotGroup& g)
{
    SubplotGroup out;
    out.title        = g.title;
    out.ylabel       = g.ylabel;
    out.ylabel_right = g.ylabel_right;
    out.kind         = g.kind;
    out.xlabel       = g.xlabel;
    out.range_from   = g.range_from;
    out.range_to     = g.range_to;
    for (const auto& f : g.fields)
        out.fields.push_back(px4_field_key(f));
    return out;
}

SubplotGroup px4_trajectory_group(const Px4LogFields& log)
{
    SubplotGroup group;
    group.kind     = SubplotKind::Trajectory;
    group.title    = "Trajectory (North / East)";
    group.xlabel   = "East [m]";
    group.ylabel   = "North [m]";
    const auto add = [&](const char* topic, const char* field, const char* label)
    {
        AutoPlotField f;
        f.topic    = topic;
        f.field    = field;
        f.label    = label;
        f.multi_id = log.best_instance(topic);
        group.fields.push_back(std::move(f));
    };
    add("vehicle_local_position", "y", "east");
    add("vehicle_local_position", "x", "position");
    add("vehicle_local_position_setpoint", "y", "east setpoint");
    add("vehicle_local_position_setpoint", "x", "setpoint");
    return group;
}

Px4PresetPlot plot_px4_group(Axes& ax, SubplotGroup group, const Px4PlotSources& sources)
{
    Px4PresetPlot             out;
    std::vector<SubplotGroup> one;
    const size_t              wanted = group.fields.size();
    one.push_back(std::move(group));
    resolve_groups(one, sources);
    if (one.empty())
    {
        out.missing = wanted;
        return out;
    }
    size_t                 blank = 0;
    std::vector<FieldData> data  = read_group(one.front(), sources, blank);
    const size_t           found = data.size() + blank;
    out.missing                  = wanted > found ? wanted - found : 0;
    if (!data.empty() || has_live(one.front(), sources))
        draw_group(ax, one.front(), data, sources, out);
    return out;
}

Px4PresetPlot plot_px4_preset(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              const Px4LogFields&       log)
{
    return plot_px4_layout(figure, std::move(groups), Px4PlotSources{&log, nullptr, {}});
}

Px4PresetPlot plot_px4_layout(Figure&                   figure,
                              std::vector<SubplotGroup> groups,
                              const Px4PlotSources&     sources)
{
    Px4PresetPlot out;

    size_t wanted = 0;
    for (const auto& g : groups)
        for (const auto& f : g.fields)
            if (!f.live || !sources.live)
                ++wanted;
    resolve_groups(groups, sources);
    if (sources.comparison)
        wanted += add_comparison_fields(groups, *sources.comparison);

    Px4PlotSources reading = sources;
    Px4LogFields   log;
    Px4LogFields   comparison;
    if (sources.log)
    {
        log         = sources.log->with_euler_cache();
        reading.log = &log;
    }
    if (sources.comparison)
    {
        comparison         = sources.comparison->with_euler_cache();
        reading.comparison = &comparison;
    }

    // Read every field first: a group whose fields all fail to read is not drawn.
    std::vector<std::pair<const SubplotGroup*, std::vector<FieldData>>> drawn;
    size_t                                                              kept = 0;
    for (const SubplotGroup& g : groups)
    {
        size_t                 blank = 0;
        std::vector<FieldData> data  = read_group(g, reading, blank);
        kept += data.size() + blank;
        if (!data.empty() || has_live(g, sources))
            drawn.emplace_back(&g, std::move(data));
    }
    out.missing = wanted > kept ? wanted - kept : 0;
    if (drawn.empty())
        return out;

    const auto [rows, cols] = px4_auto_plot_grid(static_cast<int>(drawn.size()));
    for (size_t i = 0; i < drawn.size(); ++i)
        draw_group(figure.subplot(rows, cols, static_cast<int>(i) + 1),
                   *drawn[i].first,
                   drawn[i].second,
                   sources,
                   out);
    // The time subplots pan and zoom together; the others keep their own X axis.
    for (size_t i = 1; i < out.time_axes.size(); ++i)
        out.time_axes[i]->sharex(*out.time_axes.front());
    return out;
}

// ─── Navigation ──────────────────────────────────────────────────────────

std::optional<AxisLimits> view_showing(AxisLimits view, AxisLimits data, double t)
{
    const double half = 0.5 * (view.max - view.min);
    if (!(half > 0.0) || !std::isfinite(half) || !std::isfinite(t))
        return std::nullopt;
    if (t >= view.min && t <= view.max)
        return std::nullopt;
    double mid = t;
    // Not past the ends of the data, unless `t` is there itself.
    if (data.max - data.min >= 2.0 * half)
        mid = std::clamp(t, data.min + half, data.max - half);
    else if (data.max > data.min)
        mid = 0.5 * (data.min + data.max);
    if (t < mid - half || t > mid + half)
        mid = t;
    return AxisLimits{mid - half, mid + half};
}

void show_time_on(std::span<Axes* const> axes, AxisLimits data, double t)
{
    // Read before any is set: linked axes take each other's limits.
    std::vector<std::pair<Axes*, AxisLimits>> moves;
    for (Axes* ax : axes)
        if (ax)
            if (const auto to = view_showing(ax->x_limits(), data, t))
                moves.emplace_back(ax, *to);
    for (const auto& [ax, to] : moves)
        ax->xlim(to.min, to.max);
}

}   // namespace spectra::px4
