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
#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/logs/px4_plot_kinds.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "core/axis_text_style.hpp"
#include "io/logs/log_reader.hpp"
#include "math/spectrum_view.hpp"
#include "ui/figures/subplot_ops.hpp"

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
        {
            Series* line =
                add_event_line(ax, ev.t - offset, px4_event_color_slot(ev.kind), ev.text);
            if (ev.kind == Px4EventKind::Message && ev.level >= kPx4MessageMaxLevel)
                line->opacity(kWarningLineOpacity);   // behind arming, failsafes and errors
            added.push_back(line);
        }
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

namespace
{
void break_field_samples(const Px4LogFields&  log,
                         std::vector<double>& times,
                         std::vector<double>& values,
                         double               full_turn)
{
    break_at_angle_wraps(times, values, std::abs(full_turn));
    if (log.valid())
        px4_break_at_gaps(times, values, px4_dropouts(log.reader()));
}
}   // namespace

void set_field_samples(LineSeries&         line,
                       const Px4LogFields& log,
                       std::vector<double> times,
                       std::vector<double> values,
                       double              full_turn)
{
    break_field_samples(log, times, values, full_turn);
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
    // A mode, a flag or a count has no values in between.
    if (logs::is_whole_number_type(log_field_type(log.reader(), topic, path)))
        line.draw_style(DrawStyle::StepsPost);
    return &line;
}

bool same_limits(const AxisLimits& view, const AxisLimits& fit)
{
    const double tolerance =
        1e-9 * std::max({std::abs(fit.max - fit.min), std::abs(fit.min), 1e-300});
    return std::abs(view.min - fit.min) <= tolerance && std::abs(view.max - fit.max) <= tolerance;
}

void draw_as_second_log(LineSeries& line, const Series* pair)
{
    line.line_style(LineStyle::Dashed);
    if (!pair)
        return;
    if (pair->has_auto_color())
        line.set_auto_color_index(pair->auto_color_index());
    else
        line.color(pair->color());
}

std::pair<int, int> px4_auto_plot_grid(int n)
{
    if (n <= 3)
        return {std::max(1, n), 1};
    // Two columns: a third one leaves no room for the legends beside the plots
    // (QA S7-15).  With more rows than fit the page scrolls.
    return {(n + 1) / 2, 2};
}

bool fit_px4_columns(Figure& figure, float width)
{
    if (figure.axes().empty() || !figure.axes().front() || figure.grid_cols() != 2
        || width >= kPx4TwoColumnsMinWidth * figure.axes().front()->text_scale())
        return false;
    figure.set_grid(static_cast<int>(figure.axes().size()), 1);
    return true;
}

// ─── Presets ─────────────────────────────────────────────────────────────

namespace
{

// The title and the axis labels of a group's subplot.
void label_group(Axes& ax, const SubplotGroup& group)
{
    ax.title(group.title);
    ax.grid(true);
    // A new subplot reads its X axis as its neighbour does, which may be a time of day.
    if (group.kind == SubplotKind::Spectrum || group.kind == SubplotKind::Trajectory)
    {
        ax.xaxis_datetime(false);
        ax.xaxis_time_origin(0.0);
    }
    std::string y = group.ylabel;
    switch (group.kind)
    {
        case SubplotKind::Time:
            ax.xlabel("Time (s)");
            break;
        case SubplotKind::Spectrum:
            ax.xlabel("Frequency [Hz]");
            y = "PSD [dB]";
            break;
        case SubplotKind::Spectrogram:
            ax.xlabel("Time (s)");
            y = "Frequency [Hz]";
            break;
        case SubplotKind::Trajectory:
            ax.xlabel(group.xlabel.empty() ? "East [m]" : group.xlabel);
            break;
    }
    if (!y.empty())
        ax.ylabel(y);
}

// The samples of a Spectrum group's range (the whole log when it has none).
void cut_to_range(const SubplotGroup&  group,
                  std::vector<double>& times,
                  std::vector<double>& values)
{
    if (!group.has_range())
        return;
    const auto lo   = std::lower_bound(times.begin(), times.end(), group.range_from);
    const auto hi   = std::upper_bound(lo, times.end(), group.range_to);
    const auto from = lo - times.begin();
    const auto to   = hi - times.begin();
    times           = std::vector<double>(lo, hi);
    values          = std::vector<double>(values.begin() + from, values.begin() + to);
}

// Fields of `groups` the sources hold, settled to the topic and instance to read.
void resolve_groups(std::vector<SubplotGroup>& groups,
                    const Px4PlotSources&      src,
                    std::vector<std::string>&  missing,
                    std::vector<std::string>*  notes)
{
    if (src.log)
        expand_changing_fields(groups, *src.log, src.comparison, notes);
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
                          best(src.comparison),
                          &missing);
}

// Each field once more, from the comparison log.  A spectrogram is one image, and the range of a
// spectrum is in the time of the first log.
void add_comparison_fields(std::vector<SubplotGroup>& groups, const Px4LogFields& comparison)
{
    for (const auto& g : groups)
        for (const auto& f : g.fields)
            if (!f.live && f.log_id == 1)
                return;   // the layout says where the comparison log goes
    for (auto& g : groups)
    {
        const bool pairs = g.kind == SubplotKind::Trajectory;   // X, then Y
        if (g.kind == SubplotKind::Spectrogram || g.has_range()
            || (pairs && g.fields.size() % 2 == 1))
            continue;
        std::vector<AutoPlotField> copies;
        for (size_t i = 0; i < g.fields.size(); ++i)
        {
            const AutoPlotField& f = g.fields[i];
            if (f.live)
                continue;
            AutoPlotField b = f;
            b.log_id        = 1;
            b.multi_id      = comparison.best_instance(f.topic);
            if (!comparison.has_field(b.topic, b.multi_id, b.key().path()))
            {
                if (pairs && i % 2 == 0)
                    ++i;
                else if (pairs)
                    copies.pop_back();
                continue;
            }
            b.label = kComparisonPrefix + f.label;
            copies.push_back(std::move(b));
        }
        g.fields.insert(g.fields.end(),
                        std::make_move_iterator(copies.begin()),
                        std::make_move_iterator(copies.end()));
    }
}

bool has_live(const SubplotGroup& group, const Px4PlotSources& src)
{
    return src.live
           && std::any_of(group.fields.begin(),
                          group.fields.end(),
                          [](const AutoPlotField& f) { return f.live; });
}

void plot_live_fields(Axes& ax, const SubplotGroup& group, const Px4PlotSources& src)
{
    if (src.live)
        for (const AutoPlotField& f : group.fields)
            if (f.live)
                src.live(ax, f);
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
    out.steps      = f.steps;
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

Px4GroupData read_px4_group(const SubplotGroup&          group,
                            const Px4PlotSources&        src,
                            const std::function<bool()>& stop)
{
    Px4GroupData out;
    struct Track
    {
        size_t              field;
        std::vector<double> times, values;
    };
    std::vector<Track> tracks;   // of a Trajectory
    bool               noted = false;
    for (size_t i = 0; i < group.fields.size(); ++i)
    {
        if (stop && stop())
            return out;
        const AutoPlotField& f   = group.fields[i];
        const Px4LogFields*  log = f.live ? nullptr : (f.log_id != 0 ? src.comparison : src.log);
        if (!log)
            continue;
        std::vector<double> times;
        std::vector<double> values;
        if (!log->read(f.topic, f.field, f.array_idx, f.multi_id, times, values) || times.empty())
        {
            out.missing.push_back(px4_default_field_label(f.topic, f.key().path(), f.multi_id));
            continue;
        }
        if (group.kind == SubplotKind::Time
            && std::all_of(values.begin(), values.end(), [](double v) { return std::isnan(v); }))
        {
            // A motor the vehicle does not have is NaN for the whole flight: nothing to tell.
            if (!f.topic.starts_with("actuator_"))
                out.no_values.push_back(group.title + ": " + f.label);
            continue;
        }
        out.any = true;
        if (f.scale != 1.0)
            for (double& v : values)
                v *= f.scale;
        switch (group.kind)
        {
            case SubplotKind::Time:
                break_field_samples(*log,
                                    times,
                                    values,
                                    f.scale * angle_full_turn(f.topic, f.key().path()));
                out.lines.push_back({i, std::move(times), std::move(values)});
                break;
            case SubplotKind::Spectrum:
            {
                cut_to_range(group, times, values);
                drop_non_finite(times, values);
                const std::vector<float> samples(values.begin(), values.end());
                SpectrumSeries           sp = spectrum_series(times, samples);
                // Once: the fields of a group mostly are of one topic.
                if (sp.ok() && sp.sampling.uneven && !noted)
                {
                    out.warnings.push_back(group.title + ": " + sampling_note(sp.sampling));
                    noted = true;
                }
                if (sp.ok())
                    out.lines.push_back(
                        {i, std::move(sp.frequency_hz), {sp.db.begin(), sp.db.end()}});
                else
                    out.warnings.push_back("No spectrum for " + f.label + ": " + sp.error);
                break;
            }
            case SubplotKind::Spectrogram:
            {
                // One image per subplot: the first field.
                drop_non_finite(times, values);
                const std::vector<float> samples(values.begin(), values.end());
                out.image       = spectrogram_image(times, samples);
                out.image_field = i;
                if (!out.image.ok())
                    out.warnings.push_back("No spectrogram for " + f.label + ": "
                                           + out.image.error);
                return out;
            }
            case SubplotKind::Trajectory:
                tracks.push_back({i, std::move(times), std::move(values)});
                break;
        }
    }
    // Fields come in pairs: X then Y; an odd leftover is ignored.
    for (size_t i = 0; i + 1 < tracks.size(); i += 2)
    {
        TrajectorySeries tr = trajectory_series(tracks[i].times,
                                                tracks[i].values,
                                                tracks[i + 1].times,
                                                tracks[i + 1].values);
        if (!tr.x.empty())
            out.lines.push_back({tracks[i + 1].field, std::move(tr.x), std::move(tr.y)});
        else
            out.no_values.push_back(group.title + ": " + group.fields[tracks[i + 1].field].label);
    }
    return out;
}

void draw_px4_group(Axes& ax, const SubplotGroup& group, Px4GroupData&& data, Px4PresetPlot& out)
{
    std::vector<std::pair<const AutoPlotField*, const Series*>> own;   // of the first log
    for (const Px4GroupData::Line& d : data.lines)
    {
        const AutoPlotField& f    = group.fields[d.field];
        const bool           time = group.kind == SubplotKind::Time;
        auto&                line = (time && f.right_axis ? ax.twinx() : ax).line();
        line.set_x(std::span<const double>(d.x));
        line.set_y(std::span<const double>(d.y));
        line.label(f.label);
        if (time && f.steps)
            line.draw_style(DrawStyle::StepsPost);
        if (f.log_id == 0)
            own.emplace_back(&f, &line);
        else
        {
            const auto pair = std::find_if(
                own.begin(),
                own.end(),
                [&](const auto& o)
                { return o.first->topic == f.topic && o.first->key().path() == f.key().path(); });
            draw_as_second_log(line, pair == own.end() ? nullptr : pair->second);
        }
        if (time)
            out.fields.push_back({&line, f.topic, f.key().path(), f.multi_id, f.log_id, f.scale});
    }
    if (const SpectrogramImage& img = data.image;
        group.kind == SubplotKind::Spectrogram && img.ok())
    {
        const AutoPlotField& f     = group.fields[data.image_field];
        auto&                image = ax.imshow(img.db, img.cols, img.rows);
        image.extent(img.t0, img.t1, img.f0, img.f1);
        image.colormap_range(img.db_min, img.db_max);
        image.label(f.label + " [dB]");
        image.set_show_in_legend(false);
        out.spectrograms.push_back({&image, img.t0, img.t1, img.f0, img.f1, f.log_id});
        ax.show_colorbar(true);
    }
    if (Axes* twin = ax.twin(); twin && !group.ylabel_right.empty())
        twin->ylabel(group.ylabel_right);
    if (group.kind != SubplotKind::Time)
        out.derived.push_back({&ax, px4_group_keys(group)});
    else if (data.any)
        out.time_axes.push_back(&ax);
    out.missing.insert(out.missing.end(), data.missing.begin(), data.missing.end());
    out.no_values.insert(out.no_values.end(), data.no_values.begin(), data.no_values.end());
    out.warnings.insert(out.warnings.end(), data.warnings.begin(), data.warnings.end());
    ++out.groups;
}

std::vector<SubplotGroup> px4_plan_layout(std::vector<SubplotGroup> groups,
                                          const Px4PlotSources&     sources,
                                          std::vector<std::string>& missing,
                                          std::vector<std::string>* notes)
{
    resolve_groups(groups, sources, missing, notes);
    if (sources.comparison)
        add_comparison_fields(groups, *sources.comparison);
    return groups;
}

std::vector<Axes*> make_px4_subplots(Figure& figure, const std::vector<SubplotGroup>& groups)
{
    std::vector<Axes*> out;
    Axes*              time = nullptr;
    const auto [rows, cols] = px4_auto_plot_grid(static_cast<int>(groups.size()));
    const bool unused       = std::all_of(figure.axes().begin(),
                                    figure.axes().end(),
                                    [](const auto& ax) { return !ax || ax->series().empty(); });
    if (unused)   // room for the names of the flight modes above the first title
        figure.style().margin_top = std::max(figure.style().margin_top, 46.0f);
    for (const SubplotGroup& g : groups)
    {
        Axes& ax = figure.subplot(rows, cols, static_cast<int>(out.size()) + 1);
        label_group(ax, g);
        out.push_back(&ax);
        // The time subplots pan and zoom together; the others keep their own X axis, also
        // those of live fields alone.
        if (g.kind != SubplotKind::Time
            || std::all_of(g.fields.begin(),
                           g.fields.end(),
                           [](const AutoPlotField& f) { return f.live; }))
            continue;
        if (time)
            ax.sharex(*time);
        else
            time = &ax;
    }
    return out;
}

Px4PresetPlot plot_px4_group(Axes& ax, SubplotGroup group, const Px4PlotSources& sources)
{
    Px4PresetPlot             out;
    std::vector<SubplotGroup> one;
    one.push_back(std::move(group));
    resolve_groups(one, sources, out.missing, &out.warnings);
    if (one.empty())
        return out;
    const SubplotGroup& g    = one.front();
    Px4GroupData        data = read_px4_group(g, sources);
    if (!data.any && !has_live(g, sources))
    {
        out.missing.insert(out.missing.end(), data.missing.begin(), data.missing.end());
        return out;
    }
    label_group(ax, g);
    draw_px4_group(ax, g, std::move(data), out);
    ax.auto_fit();
    plot_live_fields(ax, g, sources);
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
    groups = px4_plan_layout(std::move(groups), sources, out.missing, &out.warnings);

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
    std::vector<SubplotGroup> drawn;
    std::vector<Px4GroupData> data;
    for (SubplotGroup& g : groups)
    {
        Px4GroupData d = read_px4_group(g, reading);
        if (d.any || has_live(g, sources))
        {
            drawn.push_back(std::move(g));
            data.push_back(std::move(d));
        }
        else
            out.missing.insert(out.missing.end(), d.missing.begin(), d.missing.end());
    }
    if (drawn.empty())
        return out;

    const std::vector<Axes*> axes = make_px4_subplots(figure, drawn);
    for (size_t i = 0; i < drawn.size(); ++i)
    {
        draw_px4_group(*axes[i], drawn[i], std::move(data[i]), out);
        axes[i]->auto_fit();
        plot_live_fields(*axes[i], drawn[i], sources);
    }
    return out;
}

Axes* empty_subplot(Figure& figure)
{
    if (figure.axes().empty())
        return &figure.subplot(1, 1, 1);
    for (auto& ax : figure.axes_mut())
        if (ax && ax->series().empty())
            return ax.get();
    // A free place in the last row, else a new row, filled from the left.
    const auto rows = static_cast<size_t>(std::max(1, figure.grid_rows()));
    const auto cols = static_cast<size_t>(std::max(1, figure.grid_cols()));
    const auto in3d = [](const auto& ax) { return ax != nullptr; };
    if (std::none_of(figure.all_axes().begin(), figure.all_axes().end(), in3d))
        for (size_t i = (rows - 1) * cols; i < rows * cols; ++i)
            if (i >= figure.axes().size() || !figure.axes()[i])
                return &figure.subplot(static_cast<int>(rows),
                                       static_cast<int>(cols),
                                       static_cast<int>(i) + 1);
    const size_t last_row = std::min((rows - 1) * cols, figure.axes().size() - 1);
    return add_subplot(figure, figure.axes()[last_row].get(), /*right=*/false);
}

bool scroll_to_subplot(Figure& figure, std::uint64_t axes_id, const Rect& area)
{
    for (const auto& ax : figure.axes())
    {
        if (!ax || ax->instance_id() != axes_id)
            continue;
        const Rect& at = ax->viewport();
        if (at.h <= 0.0f || area.h <= 0.0f)
            return false;
        // With its time labels; the window keeps the offset within the page.
        const float below = at.y + at.h + figure.style().margin_bottom - (area.y + area.h);
        const float above = area.y + figure.style().margin_top - at.y;
        if (below > 0.0f)
            figure.set_scroll_offset_y(figure.scroll_offset_y() + below);
        else if (above > 0.0f)
            figure.set_scroll_offset_y(std::max(0.0f, figure.scroll_offset_y() - above));
        return true;
    }
    return false;
}

StripPlace place_mode_strip(const Figure&                figure,
                            std::span<const Axes* const> axes,
                            const Rect&                  area,
                            float                        strip_h)
{
    constexpr float kPad = 5.0f;   // between texts of a plot
    StripPlace      inside;
    for (const Axes* ax : axes)
    {
        const Rect& at = ax->viewport();
        if (at.w <= 0.0f || at.h < 3.0f * strip_h || at.y + strip_h > area.y + area.h
            || at.y + at.h < area.y + strip_h)
            continue;
        if (!inside.axes && at.y >= area.y)
            inside = {ax, at.y};

        const AxisTextMetrics text = axis_text_metrics(*ax);
        const float title = ax->get_title().empty() ? 0.0f : text.title_px;   // its letters
        const float y     = at.y - text.px(kPad) - title - strip_h;
        // Below what stands above the plot: the figure's title, or a plot with its numbers.
        float top = area.y;
        if (const Rect& s = figure.suptitle_rect(); s.h > 0.0f && s.y < at.y)
            top = std::max(top, s.y + s.h);
        for (const auto& other : figure.axes())
        {
            if (!other || other.get() == ax)
                continue;
            const Rect& o = other->viewport();
            if (o.y >= at.y || o.x >= at.x + at.w || o.x + o.w <= at.x)
                continue;
            const AxisTextMetrics below = axis_text_metrics(*other);
            float                 end   = o.y + o.h + 0.5f * below.tick_length;
            if (other->x_tick_labels_visible())
                end += below.px(kPad) + PLOT_TEXT_LINE_FACTOR * below.tick_px;
            if (!other->xlabel().empty())
                end += below.px(kPad) + PLOT_TEXT_LINE_FACTOR * below.label_px;
            top = std::max(top, end);
        }
        if (y >= top && !ax->has_presented_buffer())   // whose "Following" mark stands there
            return {ax, y};
    }
    return inside;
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
