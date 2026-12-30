#include "adapters/px4/ui/px4_log_view.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <locale>
#include <numbers>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "adapters/px4/logs/px4_csv_export.hpp"
#include "adapters/px4/logs/px4_derived.hpp"
#include "adapters/px4/logs/px4_instances.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "adapters/px4/ui/px4_layout_loader.hpp"
#include "adapters/px4/ui/ulog_file_panel.hpp"
#include "core/data_binding.hpp"
#include "core/live_objects.hpp"
#include "core/stored_samples.hpp"

namespace spectra::px4
{

namespace
{

// The 2D axes of `figure`, with their twins (the right Y axes).
template <typename Fn>
void for_each_axes(Figure& figure, Fn&& fn)
{
    for (auto& axp : figure.axes_mut())
        if (axp)
            fn(*axp);
}

// Whether `ax` or its twin holds the series with this instance ID.
bool held_by(const Axes& ax, std::uint64_t id)
{
    for (const auto& sp : ax.series())
        if (sp->instance_id() == id)
            return true;
    if (const Axes* twin = ax.twin())
        for (const auto& sp : twin->series())
            if (sp->instance_id() == id)
                return true;
    return false;
}

bool holds_any(const Axes& ax, const std::vector<std::uint64_t>& ids)
{
    return std::any_of(ids.begin(), ids.end(), [&ax](std::uint64_t id) { return held_by(ax, id); });
}

// The series with these instance IDs, of `ax` or its twin, in `ids` order.
std::vector<Series*> series_with(const Axes& ax, const std::vector<std::uint64_t>& ids)
{
    std::vector<Series*> out;
    out.reserve(ids.size());
    const auto& own  = ax.series();
    size_t      next = 0;   // they usually follow each other on the axes
    for (std::uint64_t id : ids)
    {
        if (next < own.size() && own[next]->instance_id() == id)
        {
            out.push_back(own[next++].get());
            continue;
        }
        const Axes* holders[] = {&ax, ax.twin()};
        for (const Axes* h : holders)
        {
            if (!h)
                continue;
            for (const auto& sp : h->series())
                if (sp->instance_id() == id)
                {
                    out.push_back(sp.get());
                    if (h == &ax)
                        next = static_cast<size_t>(&sp - own.data()) + 1;
                    break;
                }
        }
    }
    return out;
}

// Names the source of a line of the log `file`, so that a layout finds it again.  A formula
// has no such name.
void bind_to_log(Series&            line,
                 const std::string& file,
                 const std::string& topic,
                 const std::string& path,
                 uint8_t            multi_id,
                 double             scale)
{
    if (topic == kFormulaTopic)
        return;
    DataBinding b;
    b.scheme = BindingScheme::Ulog;
    b.source = multi_id == 0 ? topic : topic + "/" + std::to_string(multi_id);
    b.field  = path;
    b.file   = file;
    if (scale != 1.0)
        b.steps = std::format("Scale:{}", scale);
    line.set_data_binding(format_data_binding(b));
}

bool has_samples(const Axes& ax)
{
    for (const Axes* holder : std::initializer_list<const Axes*>{&ax, ax.twin()})
        if (holder)
            for (const auto& s : holder->series())
                if (s && !s->is_reference_line())
                    return true;
    return false;
}

std::pair<AxisLimits, AxisLimits> fit_of(const Axes& ax)
{
    AxisLimits x;
    AxisLimits y;
    ax.fitted_limits(x, y);
    return {x, y};
}

// The file of the first line of a log on `ax`; "" when none names one.
std::string first_log_on(const Axes& ax)
{
    for (const Axes* holder : std::initializer_list<const Axes*>{&ax, ax.twin()})
        for (size_t i = 0; holder && i < holder->series().size(); ++i)
            if (const auto b = parse_data_binding(holder->series()[i]->data_binding());
                b && b->scheme == BindingScheme::Ulog && !b->file.empty())
                return b->file;
    return {};
}

// A label that a view gave the time axis, whatever its origin was then.
bool is_time_label(const std::string& label)
{
    for (const TimeOrigin origin :
         {TimeOrigin::Boot, TimeOrigin::LogStart, TimeOrigin::Arming, TimeOrigin::Utc})
        if (label == time_origin_axis_label(origin))
            return true;
    return label == "Time (s)";
}

// A spectrum, a field over another one, or a plane of a 3D plot.
bool x_is_no_time(const Series& line)
{
    const auto b = parse_data_binding(line.data_binding());
    return b
           && (b->steps.find("FFT") != std::string::npos || !b->x_source.empty()
               || !b->z_field.empty());
}

// The factor of a field that bind_to_log() named; 1 for one that was changed otherwise.
double scale_of(const DataBinding& b)
{
    static constexpr std::string_view SCALE = "Scale:";
    if (!b.steps.starts_with(SCALE) || b.steps.find(';') != std::string::npos)
        return 1.0;
    std::istringstream in(b.steps.substr(SCALE.size()));
    in.imbue(std::locale::classic());
    double scale = 1.0;
    return in >> scale ? scale : 1.0;
}

}   // namespace

Px4LogView::Px4LogView(const logs::ULogLogReader& index)
    : index_(index), fields_(index), timeline_(build_px4_timeline(index.ulog())),
      lease_(std::make_shared<Px4LogLease>())
{
}

Px4LogView::~Px4LogView()
{
    lease_->close();
}

// ─── Plotting ────────────────────────────────────────────────────────────

LineSeries* Px4LogView::plot_field(Axes&              ax,
                                   const std::string& topic,
                                   const std::string& path,
                                   uint8_t            multi_id,
                                   std::string&       error,
                                   const FieldStyle&  style)
{
    const bool first = ax.series().empty();
    // Linked plots have one time range: also that of a plot without lines yet.
    // A right Y axis has the time axis of its plot.
    Axes&                    host   = ax.is_twin() && ax.twin_host() ? *ax.twin_host() : ax;
    const std::vector<Axes*> linked = host.shared_x_axes();
    const bool               timed =
        has_samples(host)
        || std::any_of(linked.begin(), linked.end(), [](const Axes* a) { return has_samples(*a); });
    const AxisLimits x      = host.x_limits();
    const bool       keep_x = timed && (style.keep_time || !same_limits(x, fit_of(host).first));
    // auto_fit() fits the right Y axis too.
    std::vector<std::pair<Axes*, AxisLimits>> keep_y;
    for (Axes* holder : {&ax, ax.twin()})
        if (holder && has_samples(*holder)
            && !same_limits(holder->y_limits(), fit_of(*holder).second))
            keep_y.emplace_back(holder, holder->y_limits());
    LineSeries* line =
        plot_px4_field(ax, fields_, topic, path, multi_id, error, style.label, style.scale);
    if (!line)
        return nullptr;
    if (!style.decorate)
        draw_as_second_log(*line, style.pair);
    remember(*line, {topic, path, multi_id, style.scale, 0.0, 0.0, style.decorate});
    if (style.decorate || !file_.empty())   // the second log of a comparison only by its name
        bind_to_log(*line, file_, topic, path, multi_id, style.scale);
    shift_series(ax);
    if (first && ax.xlabel().empty())
        ax.xlabel(time_label_);
    if (style.decorate)
        decorate(ax);
    ax.auto_fit();
    if (keep_x)
        host.xlim(x.min, x.max);
    for (const auto& [holder, y] : keep_y)
        holder->ylim(y.min, y.max);
    return line;
}

void Px4LogView::show_own_time(Figure& figure, const Px4LogView& comparison)
{
    const auto of = [](const Axes& ax, const Px4LogView& view, auto&& fn)
    {
        for (const Axes* holder : std::initializer_list<const Axes*>{&ax, ax.twin()})
            if (holder)
                for (const auto& s : holder->series())
                    if (view.plotted_field(s.get()))
                        fn(*s);
    };
    // Linked plots have one range: that of all of them.
    AxisLimits         range{std::numeric_limits<double>::infinity(),
                     -std::numeric_limits<double>::infinity()};
    std::vector<Axes*> mixed;
    for (Axes* ax : time_axes(figure))
    {
        of(*ax,
           *this,
           [&](const Series& s)
           {
               const auto* line = dynamic_cast<const LineSeries*>(&s);
               if (!line || line->x_data().empty())
                   return;
               range.min = std::min(range.min, line->x_offset() + line->x_data().front());
               range.max = std::max(range.max, line->x_offset() + line->x_data().back());
           });
        bool other = false;
        of(*ax, comparison, [&](const Series&) { other = true; });
        if (other && !ax->explicit_xlim())
            mixed.push_back(ax);
    }
    if (mixed.empty() || !(range.max > range.min))
        return;
    const double pad = 0.05 * (range.max - range.min);
    for (Axes* ax : mixed)
        ax->xlim(range.min - pad, range.max + pad);
}

void Px4LogView::take(const Px4PresetPlot& out, uint8_t log_id)
{
    for (const auto& f : out.fields)
        if (f.log_id == log_id)
        {
            remember(*f.series, {f.topic, f.path, f.multi_id, f.scale, 0.0, 0.0, log_id == 0});
            if (log_id == 0 || !file_.empty())
                bind_to_log(*f.series, file_, f.topic, f.path, f.multi_id, f.scale);
        }
    for (const auto& s : out.spectrograms)
        if (s.log_id == log_id)
            images_[s.image->instance_id()] = {s.t0, s.t1, s.f0, s.f1};
}

Px4PresetPlot Px4LogView::plot_preset(Figure&                   figure,
                                      std::vector<SubplotGroup> groups,
                                      Px4LogView*               comparison,
                                      const LiveSink&           live)
{
    Px4PresetPlot out = plot_px4_layout(
        figure,
        std::move(groups),
        Px4PlotSources{&fields_, comparison ? &comparison->fields_ : nullptr, live});
    take(out, 0);
    if (comparison)
        comparison->take(out, 1);
    for (const auto& d : out.derived)
        derived_[d.axes->instance_id()] = d.group;
    for_each_axes(figure,
                  [&](Axes& ax)
                  {
                      if (shift_series(ax) && derived_group(ax))
                          label_image(ax);
                      if (comparison)
                          comparison->shift_series(ax);
                  });
    for (Axes* ax : out.time_axes)
    {
        ax->xlabel(time_label_);
        decorate(*ax);
    }
    label_time_axes(figure);
    if (comparison)
        show_own_time(figure, *comparison);
    return out;
}

void Px4LogView::expect(Figure&                          figure,
                        const std::vector<Axes*>&        axes,
                        const std::vector<SubplotGroup>& groups)
{
    const auto span = px4_log_time_span(fields_.reader());
    for (size_t i = 0; i < axes.size(); ++i)
    {
        const auto& fields = groups[i].fields;
        if (groups[i].kind != SubplotKind::Time
            || std::all_of(fields.begin(), fields.end(), [](const auto& f) { return f.live; }))
            continue;
        axes[i]->xlabel(time_label_);
        if (span)
            axes[i]->xlim(span->first_s - offset_, span->last_s - offset_);
        decorate(*axes[i]);
    }
    label_time_axes(figure);
}

Px4PresetPlot Px4LogView::add_group(Axes&               ax,
                                    const SubplotGroup& group,
                                    Px4GroupData        data,
                                    Px4LogView*         comparison)
{
    // The lines first, then the flight modes, as in plot_preset(): the colours of the lines
    // follow their places on the axes.
    const auto decor = decor_.find(ax.instance_id());
    if (decor != decor_.end())
    {
        std::vector<Series*> old = series_with(ax, decor->second.series);
        remove_series_from(ax, old);
        decor->second.series.clear();
    }
    Px4PresetPlot out;
    draw_px4_group(ax, group, std::move(data), out);
    take(out, 0);
    if (comparison)
        comparison->take(out, 1);
    for (const auto& d : out.derived)
        derived_[d.axes->instance_id()] = d.group;
    if (shift_series(ax) && derived_group(ax))
        label_image(ax);
    if (comparison)
        comparison->shift_series(ax);
    if (decor != decor_.end())
        redecorate(ax, decor->second);
    return out;
}

Px4PresetPlot Px4LogView::plot_group(Axes& ax, SubplotGroup group)
{
    Px4PresetPlot out = plot_px4_group(ax, std::move(group), Px4PlotSources{&fields_, nullptr, {}});
    take(out, 0);
    for (const auto& d : out.derived)
        derived_[d.axes->instance_id()] = d.group;
    shift_series(ax);
    for (Axes* time : out.time_axes)
    {
        time->xlabel(time_label_);
        decorate(*time);
    }
    return out;
}

void Px4LogView::compare_group(Axes& ax, Px4LogView* comparison)
{
    const SubplotGroup* shown = derived_group(ax);
    if (!shown || shown->kind == SubplotKind::Spectrogram)
        return;
    SubplotGroup own = *shown;
    std::erase_if(own.fields, [](const AutoPlotField& f) { return f.log_id != 0; });
    const Px4PlotSources      src{&fields_, comparison ? &comparison->fields_ : nullptr, {}};
    std::vector<std::string>  missing;
    std::vector<SubplotGroup> groups = px4_plan_layout({std::move(own)}, src, missing);
    if (groups.empty() || groups.front().fields.size() == shown->fields.size())
        return;
    Px4GroupData data = read_px4_group(groups.front(), src);
    if (!data.any)
        return;
    std::vector<Series*> old;
    for (const auto& s : ax.series())
        old.push_back(s.get());
    remove_series_from(ax, old);
    add_group(ax, groups.front(), std::move(data), comparison);
    ax.auto_fit();
}

struct Px4LogView::Plots
{
    decltype(Px4LogView::decor_)        decor;
    decltype(Px4LogView::plotted_)      plotted;
    decltype(Px4LogView::gone_)         gone;
    decltype(Px4LogView::images_)       images;
    decltype(Px4LogView::derived_)      derived;
    decltype(Px4LogView::derived_seen_) derived_seen;
    decltype(Px4LogView::foreign_)      foreign;
    decltype(Px4LogView::unmarked_)     unmarked;
    decltype(Px4LogView::mark_)         mark;
    bool                                show_modes{true};
    bool                                show_events{true};
};

std::shared_ptr<Px4LogView::Plots> Px4LogView::take_plots()
{
    return std::make_shared<Plots>(Plots{std::exchange(decor_, {}),
                                         std::exchange(plotted_, {}),
                                         std::exchange(gone_, {}),
                                         std::exchange(images_, {}),
                                         std::exchange(derived_, {}),
                                         std::exchange(derived_seen_, {}),
                                         std::exchange(foreign_, {}),
                                         std::exchange(unmarked_, {}),
                                         mark_,
                                         show_modes_,
                                         show_events_});
}

void Px4LogView::give_plots(Plots& plots)
{
    decor_        = std::move(plots.decor);
    plotted_      = std::move(plots.plotted);
    gone_         = std::move(plots.gone);
    images_       = std::move(plots.images);
    derived_      = std::move(plots.derived);
    derived_seen_ = std::move(plots.derived_seen);
    foreign_      = std::move(plots.foreign);
    unmarked_     = std::move(plots.unmarked);
    mark_         = plots.mark;
    show_modes_   = plots.show_modes;
    show_events_  = plots.show_events;
}

void Px4LogView::adopt(Axes&         ax,
                       const Series& s,
                       std::string   topic,
                       std::string   path,
                       uint8_t       multi_id,
                       double        scale,
                       double        origin)
{
    const bool decorates = !marks_of_other(ax);
    remember(s, {std::move(topic), std::move(path), multi_id, scale, origin, 0.0, decorates});
    // One that a layout filled has the shift that was saved.
    if (s.time_shift() != 0.0)
    {
        plotted_[s.instance_id()].shift = s.time_shift();
        set_time_shift(s.time_shift());
    }
    shift_series(ax);
    if (origin_ != 0.0)
        ax.xlabel(time_label_);
    if (decorates)
        unmarked_.insert(ax.instance_id());   // see hold_marks()
}

namespace
{
// Without the time shift.
double first_x_of(const Series& s)
{
    const auto* line = dynamic_cast<const LineSeries*>(&s);
    return line && !line->x_data().empty()
               ? spectra::detail::StoredSamples::source_x_offset(s) + line->x_data().front()
               : 0.0;
}
}   // namespace

// `field.origin` is that of the line as it is.
void Px4LogView::remember(const Series& line, PlottedField field)
{
    field.first_t                = first_x_of(line) + field.origin;
    field.binding                = line.data_binding();
    plotted_[line.instance_id()] = std::move(field);
}

void Px4LogView::filled(const Series& s,
                        bool          mine,
                        std::string   topic,
                        std::string   path,
                        uint8_t       multi_id)
{
    double origin = 0.0;
    // At once: who filled it fits the plot to it.
    if (Series* line = mine && origin_ != 0.0 ? live_series(s.instance_id()) : nullptr)
    {
        origin = origin_;
        spectra::detail::StoredSamples::source_x_offset(
            *line,
            spectra::detail::StoredSamples::source_x_offset(*line) - origin);
    }
    filled_[s.instance_id()] = {mine, std::move(topic), std::move(path), multi_id, origin};
}

bool Px4LogView::marks_of_other(const Axes& ax) const
{
    const std::string first = file_.empty() ? std::string() : first_log_on(ax);
    return !first.empty() && first != file_;
}

std::optional<bool> Px4LogView::is_named(const Series& s) const
{
    const auto b = file_.empty() ? std::nullopt : parse_data_binding(s.data_binding());
    if (!b || b->scheme != BindingScheme::Ulog || b->file.empty())
        return std::nullopt;
    return b->file == file_;
}

bool Px4LogView::shows_line(const Axes& ax) const
{
    const auto mine = [this](const auto& s) { return plotted_.contains(s->instance_id()); };
    return std::ranges::any_of(ax.series(), mine)
           || (ax.twin() && std::ranges::any_of(ax.twin()->series(), mine));
}

void Px4LogView::undecorate(Axes& ax)
{
    unmarked_.erase(ax.instance_id());
    const auto decor = decor_.extract(ax.instance_id());
    if (!decor)
        return;
    std::vector<Series*> marks = series_with(ax, decor.mapped().series);
    remove_series_from(ax, marks);
}

void Px4LogView::track_lines(Figure& figure)
{
    bool lost = false;   // a line of `ax` shows another log now
    // What a line got otherwise than from this view.
    std::optional<double> shift;
    // The lines known by these entries: undo and redo made one of them anew, or gave one
    // its earlier samples.
    const auto known_again = [&](Axes& ax, const Series& s, auto& entries, auto entry)
    {
        PlottedField field = std::move(entry->second);
        entries.erase(entry);
        field.origin = field.first_t - first_x_of(s);
        if (field.decorates)
            unmarked_.insert(ax.instance_id());
        foreign_.erase(s.instance_id());
        remember(s, std::move(field));
    };
    const auto visit = [&](Axes& ax, Axes& holder)
    {
        for (const auto& sp : holder.series())
        {
            const std::uint64_t id = sp->instance_id();
            // Not when it was undone since.
            if (auto given = filled_.extract(id);
                given && is_named(*sp).value_or(given.mapped().mine) == given.mapped().mine)
            {
                Filled& line = given.mapped();
                if (auto was = plotted_.extract(id))
                {
                    lost = true;
                    gone_.insert_or_assign(id, std::move(was.mapped()));
                }
                foreign_.insert(id);
                // The spectrum of a field has no flight modes, nor has a field over another.
                const auto b = parse_data_binding(sp->data_binding());
                if (line.mine && b && !x_is_no_time(*sp))
                {
                    foreign_.erase(id);
                    adopt(ax,
                          *sp,
                          std::move(line.topic),
                          std::move(line.path),
                          line.multi_id,
                          scale_of(*b),
                          line.origin);
                }
            }
            if (const auto f = plotted_.find(id); f != plotted_.end()
                                                  && f->second.binding != sp->data_binding()
                                                  && is_named(*sp) == false)
            {
                lost = true;
                foreign_.insert(id);
                gone_.insert_or_assign(id, std::move(f->second));
                plotted_.erase(f);
            }
            if (const auto f = plotted_.find(id); f != plotted_.end())
            {
                f->second.node   = sp->node_id();
                f->second.figure = &figure;
                if (sp->time_shift() != f->second.shift && !sp->data_binding().empty()
                    && !x_is_no_time(*sp))
                    shift = f->second.shift = sp->time_shift();
                continue;
            }
            if (const auto was = gone_.find(id); was != gone_.end() && is_named(*sp) == true)
            {
                known_again(ax, *sp, gone_, was);
                continue;
            }
            if (sp->is_reference_line() || sp->node_id() == 0 || foreign_.contains(id))
                continue;
            const auto old = std::find_if(
                plotted_.begin(),
                plotted_.end(),
                [&](const auto& p)
                { return p.second.node == sp->node_id() && p.second.figure == &figure; });
            if (old == plotted_.end())
                foreign_.insert(id);
            else
                known_again(ax, *sp, plotted_, old);
        }
    };
    const auto find_group = [&](const Axes& ax)
    {
        if (derived_.contains(ax.instance_id()))
        {
            derived_seen_[ax.instance_id()] = {&figure, ax.node_id()};
            return;
        }
        for (auto it = derived_seen_.begin(); it != derived_seen_.end(); ++it)
            if (ax.node_id() != 0 && it->second == std::pair{&std::as_const(figure), ax.node_id()})
            {
                if (auto group = derived_.extract(it->first))
                {
                    group.key() = ax.instance_id();
                    derived_.insert(std::move(group));
                }
                derived_seen_.erase(it);
                return;
            }
    };
    for_each_axes(figure,
                  [&](Axes& ax)
                  {
                      find_group(ax);
                      lost = false;
                      visit(ax, ax);
                      if (Axes* twin = ax.twin())
                          visit(ax, *twin);
                      if (lost && (!shows_line(ax) || marks_of_other(ax)))
                          undecorate(ax);
                      if (unmarked_.contains(ax.instance_id()))
                      {
                          if (ax.series().empty() && (!ax.twin() || ax.twin()->series().empty()))
                          {
                              unmarked_.erase(ax.instance_id());
                              decor_.erase(ax.instance_id());
                          }
                          else
                              decorate(ax);
                      }
                  });
    if (shift)
        set_time_shift(*shift);
}

const Px4LogView::PlottedField* Px4LogView::plotted_field(const Series* s) const
{
    const auto it = plotted_.find(s->instance_id());
    return it == plotted_.end() ? nullptr : &it->second;
}

const SubplotGroup* Px4LogView::derived_group(const Axes& ax) const
{
    const auto it = derived_.find(ax.instance_id());
    return it == derived_.end() || ax.series().empty() ? nullptr : &it->second;
}

// ─── Time origin ─────────────────────────────────────────────────────────

void Px4LogView::set_time_origin(double origin, std::string label, bool time_of_day)
{
    origin_      = origin;
    offset_      = origin_ - shift_;
    time_label_  = std::move(label);
    time_of_day_ = time_of_day;
}

void Px4LogView::set_time_shift(double shift)
{
    shift_  = shift;
    offset_ = origin_ - shift_;
    // All of them now: those of a figure that is not on screen are read by others too.
    for (auto& [id, field] : plotted_)
        if (Series* s = live_series(id))
            shift_line(*s, field);
}

bool Px4LogView::shift_line(Series& s, PlottedField& field) const
{
    if (field.shift == shift_)
        return false;
    // A formula has no binding: it can have a shift of its own as well.
    const bool all_ours = s.time_shift() == field.shift || !s.data_binding().empty();
    if (!x_is_no_time(s))
        s.time_shift(all_ours ? shift_ : s.time_shift() + (shift_ - field.shift));
    field.shift = shift_;
    return true;
}

// The time axis of a Spectrogram.
void Px4LogView::label_image(Axes& ax)
{
    ax.xlabel(time_label_);
    ax.xaxis_datetime(time_of_day_);
}

bool Px4LogView::shift_series(Axes& ax)
{
    bool       moved = false;
    const auto visit = [&](Axes& holder)
    {
        for (const auto& sp : holder.series())
        {
            if (const auto f = plotted_.find(sp->instance_id()); f != plotted_.end())
            {
                moved |= shift_line(*sp, f->second);
                if (f->second.origin == origin_)
                    continue;
                spectra::detail::StoredSamples::source_x_offset(
                    *sp,
                    spectra::detail::StoredSamples::source_x_offset(*sp)
                        + (f->second.origin - origin_));
                f->second.origin = origin_;
                moved            = true;
            }
            else if (const auto m = images_.find(sp->instance_id()); m != images_.end())
            {
                Spectrogram& img = m->second;
                auto*        s   = dynamic_cast<ImageSeries*>(sp.get());
                if (!s || img.offset == offset_)
                    continue;
                s->extent(img.t0 - offset_, img.t1 - offset_, img.f0, img.f1);
                img.origin = origin_;
                img.offset = offset_;
                moved      = true;
            }
        }
    };
    visit(ax);
    if (Axes* twin = ax.twin())
        visit(*twin);
    return moved;
}

double Px4LogView::image_origin(const Axes& ax) const
{
    for (const auto& sp : ax.series())
        if (const auto m = images_.find(sp->instance_id()); m != images_.end())
            return m->second.origin;
    return origin_;
}

void Px4LogView::apply_time_offset(Figure& figure)
{
    // The view moves with the time origin.  The limits are read before any is set:
    // linked axes take each other's.
    struct View
    {
        Axes*      ax;
        AxisLimits xl;
    };
    std::vector<View> views;
    for_each_axes(figure,
                  [&](Axes& ax)
                  {
                      const auto   decor = decor_.find(ax.instance_id());
                      const bool   mine  = decor != decor_.end();
                      const bool   image = derived_group(ax) != nullptr;
                      const double before =
                          mine ? decor->second.origin : (image ? image_origin(ax) : origin_);
                      const bool moved = shift_series(ax);
                      if (!mine && !(image && moved))
                          return;
                      if (before == origin_)
                          return;
                      if (!mine)
                          label_image(ax);
                      if (const auto xl = ax.explicit_xlim(); xl && !ax.has_presented_buffer())
                          views.push_back(
                              {&ax, {xl->min + (before - origin_), xl->max + (before - origin_)}});
                  });
    for (const View& v : views)
        v.ax->xlim(v.xl.min, v.xl.max);
}

// ─── Flight modes and events ─────────────────────────────────────────────

void Px4LogView::redecorate(Axes& ax, AxesDecor& d)
{
    std::vector<Series*> old = series_with(ax, d.series);
    remove_series_from(ax, old);
    d.series.clear();
    d.event_series.clear();
    d.mark_series = 0;
    d.mark.reset();
    for (Series* s : add_timeline(ax, timeline_, show_modes_, false, offset_))
        d.series.push_back(s->instance_id());
    for (Series* s : add_timeline(ax, timeline_, false, show_events_, offset_))
    {
        d.series.push_back(s->instance_id());
        d.event_series.push_back(s->instance_id());
    }
    d.modes = d.has_modes = show_modes_;
    d.events = d.has_events = show_events_;
    d.origin                = origin_;
    d.offset                = offset_;
    put_time_mark(ax, d);
}

void Px4LogView::put_time_mark(Axes& ax, AxesDecor& d)
{
    const std::optional<double> want = show_events_ ? mark_ : std::nullopt;
    if (d.mark == want)
        return;
    if (d.mark_series != 0)
    {
        std::vector<Series*> old = series_with(ax, {d.mark_series});
        remove_series_from(ax, old);
        std::erase(d.series, d.mark_series);
        d.mark_series = 0;
    }
    if (want)
    {
        d.mark_series = add_event_line(ax,
                                       *want - offset_,
                                       px4_event_color_slot(Px4EventKind::Message),
                                       "Selected time",
                                       "-")
                            ->instance_id();
        d.series.push_back(d.mark_series);
    }
    d.mark = want;
}

void Px4LogView::restyle(Axes& ax, AxesDecor& d)
{
    if ((show_modes_ && !d.has_modes) || (show_events_ && !d.has_events))
    {
        redecorate(ax, d);
        return;
    }
    const std::unordered_set<std::uint64_t> events(d.event_series.begin(), d.event_series.end());
    for (Series* s : series_with(ax, d.series))
    {
        const std::uint64_t id = s->instance_id();
        if (d.offset != offset_)
            s->x_offset(s->x_offset() + (d.offset - offset_));
        if (id == d.mark_series)
            continue;
        const bool event = events.contains(id);
        // Only on a click: one hidden by hand stays hidden until then.
        if (event ? d.events != show_events_ : d.modes != show_modes_)
            s->visible(event ? show_events_ : show_modes_);
    }
    d.modes  = show_modes_;
    d.events = show_events_;
    d.origin = origin_;
    d.offset = offset_;
    put_time_mark(ax, d);
}

void Px4LogView::take_marks_off(Figure& figure)
{
    for_each_axes(figure,
                  [this](Axes& ax)
                  {
                      const auto it = decor_.find(ax.instance_id());
                      if (it == decor_.end())
                          return;
                      std::vector<Series*> marks = series_with(ax, it->second.series);
                      remove_series_from(ax, marks);
                      it->second.series.clear();
                      unmarked_.insert(ax.instance_id());
                  });
}

void Px4LogView::decorate(Axes& ax)
{
    if (hold_marks_)
    {
        unmarked_.insert(ax.instance_id());
        return;
    }
    unmarked_.erase(ax.instance_id());
    AxesDecor& d = decor_[ax.instance_id()];
    // That of a log whose place this one took, too: label_time_axes() brings it up to date.
    if (!d.xlabel && (ax.xlabel() == time_label_ || is_time_label(ax.xlabel())))
    {
        d.xlabel      = ax.xlabel();
        d.time_of_day = d.time_of_day || *d.xlabel == time_origin_axis_label(TimeOrigin::Utc);
    }
    // Already there (a second field on the same axes): leave them.
    if (!d.series.empty() && holds_any(ax, d.series))
        restyle(ax, d);
    else
        redecorate(ax, d);
}

std::vector<Px4LogView::ModeBand> Px4LogView::mode_bands(const Axes& ax) const
{
    std::vector<ModeBand> out;
    const auto            it = decor_.find(ax.instance_id());
    // The bands come first, one per span (see add_timeline()).
    if (!show_modes_ || it == decor_.end() || !it->second.modes
        || it->second.series.size() < timeline_.spans.size())
        return out;
    for (size_t i = 0; i < timeline_.spans.size(); ++i)
        for (const auto& s : ax.series())
            if (s->instance_id() == it->second.series[i])
                out.push_back({&timeline_.spans[i], s.get()});
    return out;
}

std::vector<Px4LogView::EventMark> Px4LogView::event_marks(const Axes& ax) const
{
    std::vector<EventMark> out;
    const auto             it = decor_.find(ax.instance_id());
    // The dropouts come before the events (see add_timeline()).
    const size_t dropouts = timeline_.dropouts.size();
    if (!show_events_ || it == decor_.end() || !it->second.events
        || it->second.event_series.size() != dropouts + timeline_.events.size())
        return out;
    std::unordered_map<std::uint64_t, const Series*> drawn;
    for (const auto& s : ax.series())
        drawn.emplace(s->instance_id(), s.get());
    for (size_t i = 0; i < it->second.event_series.size(); ++i)
        if (const auto s = drawn.find(it->second.event_series[i]); s != drawn.end())
        {
            if (i < dropouts)
                out.push_back({timeline_.dropouts[i].t0, timeline_.dropouts[i].t1, s->second});
            else
                out.push_back({timeline_.events[i - dropouts].t,
                               timeline_.events[i - dropouts].t,
                               s->second});
        }
    return out;
}

bool Px4LogView::decorates(const Axes& ax) const
{
    return decor_.contains(ax.instance_id()) || unmarked_.contains(ax.instance_id());
}

// The time label stands below the lowest plot of a column whose plots share their time axis: the
// others show no numbers either.
void Px4LogView::label_time_axes(Figure& figure)
{
    const auto&  axes = figure.axes();
    const size_t cols = static_cast<size_t>(std::max(1, figure.grid_cols()));
    for (size_t i = 0; i < axes.size(); ++i)
    {
        const auto it = axes[i] ? decor_.find(axes[i]->instance_id()) : decor_.end();
        if (it == decor_.end())
            continue;
        AxesDecor&         d       = it->second;
        const std::string& current = axes[i]->xlabel();
        if (d.time_of_day != time_of_day_)
        {
            axes[i]->xaxis_datetime(time_of_day_);
            d.time_of_day = time_of_day_;
        }
        if (!d.xlabel || current != *d.xlabel)
            continue;   // named by hand
        bool below = false;
        for (size_t j = i + cols; j < axes.size() && !below; j += cols)
        {
            const auto& peers = axes[i]->shared_x_axes();
            below             = axes[j] && decorates(*axes[j])
                    && std::find(peers.begin(), peers.end(), axes[j].get()) != peers.end();
        }
        const std::string want = below ? std::string() : time_label_;
        if (current != want)
            axes[i]->xlabel(want);
        d.xlabel = want;
    }
}

void Px4LogView::update(Figure& figure)
{
    track_lines(figure);
    apply_time_offset(figure);
    label_time_axes(figure);
    for_each_axes(
        figure,
        [this](Axes& ax)
        {
            const auto it = derived_.find(ax.instance_id());
            if (it == derived_.end() || it->second.kind != SubplotKind::Trajectory
                || ax.series().empty())
                return;
            const Rect& area = ax.viewport();
            if (const auto to =
                    next_track_limits(it->second, ax.x_limits(), ax.y_limits(), area.w, area.h))
            {
                ax.xlim(to->first.min, to->first.max);
                ax.ylim(to->second.min, to->second.max);
            }
        });
    for_each_axes(figure,
                  [this](Axes& ax)
                  {
                      const auto it = decor_.find(ax.instance_id());
                      if (it == decor_.end())
                          return;
                      AxesDecor&           d    = it->second;
                      std::vector<Series*> held = series_with(ax, d.series);
                      // Its decorations were removed with the rest of the plot.
                      if (!d.series.empty() && held.empty())
                      {
                          decor_.erase(it);
                          return;
                      }
                      // They go with the last line, and come back with it.
                      const size_t all =
                          ax.series().size() + (ax.twin() ? ax.twin()->series().size() : 0);
                      if (all > held.size())
                          d.had_lines = true;
                      else if (d.had_lines)
                      {
                          remove_series_from(ax, held);
                          decor_.erase(it);
                          return;
                      }
                      // Forget decorations removed by hand.
                      if (held.size() != d.series.size())
                      {
                          d.series.clear();
                          for (const Series* s : held)
                              d.series.push_back(s->instance_id());
                          d.has_modes = d.has_events = false;   // all of them at the next click
                      }
                      if (d.modes != show_modes_ || d.events != show_events_ || d.offset != offset_
                          || d.mark != (show_events_ ? mark_ : std::nullopt))
                      {
                          restyle(ax, d);
                          held = series_with(ax, d.series);
                      }
                      refit_mode_bands(ax, held);
                  });
}

std::vector<Axes*> Px4LogView::time_axes(Figure& figure) const
{
    std::vector<Axes*> out;
    for_each_axes(figure,
                  [&](Axes& ax)
                  {
                      if (decorates(ax))
                          out.push_back(&ax);
                  });
    return out;
}

bool Px4LogView::center_on(Figure& figure, double t, double half_width)
{
    const std::vector<Axes*> axes = time_axes(figure);
    if (axes.empty())
        return false;
    const auto span = px4_log_time_span(fields_.reader());
    AxisLimits data{t - offset_, t - offset_};
    if (span)
        data = {span->first_s - offset_, span->last_s - offset_};
    if (half_width > 0.0)
        for (Axes* ax : axes)
            ax->xlim(t - offset_ - half_width, t - offset_ + half_width);
    else
        show_time_on(axes, data, t - offset_);
    mark_ = t;
    return true;
}

void Px4LogView::follow(Figure& figure, double t)
{
    const double x = t - offset_;
    for (Axes* ax : time_axes(figure))
    {
        const AxisLimits xl = ax->x_limits();
        if (x >= xl.min && x <= xl.max)
            continue;
        const double half = 0.5 * (xl.max - xl.min);
        ax->xlim(x - half, x + half);
    }
}

// ─── CSV ─────────────────────────────────────────────────────────────────

std::vector<Px4LogView::CsvColumn> Px4LogView::csv_columns(const Figure&             figure,
                                                           std::vector<std::string>* skipped) const
{
    std::vector<CsvColumn>          columns;
    std::unordered_set<std::string> seen;
    auto                            visit = [&](const Axes& ax)
    {
        for (const auto& s : ax.series())
        {
            const PlottedField* f = plotted_field(s.get());
            if (!f)
            {
                if (skipped && !s->is_reference_line())
                    skipped->push_back(s->label().empty() ? std::string("a line without a name")
                                                          : s->label());
                continue;
            }
            std::string header = px4_default_field_label(f->topic, f->path, f->multi_id);
            if (std::abs(f->scale * std::numbers::pi / 180.0 - 1.0) < 1e-6)
                header += " [deg]";
            else if (f->scale != 1.0)
                header += std::format(" x{:g}", f->scale);
            else if (const DerivedSignalDef* def = find_derived_signal(f->topic, f->path);
                     def && *def->unit)
                header += std::string(" [") + def->unit + "]";
            if (seen.insert(header).second)
                columns.push_back({std::move(header), *f});
        }
    };
    for (const auto& axp : figure.axes())
    {
        if (!axp)
            continue;
        visit(*axp);
        if (const Axes* twin = axp->twin())
            visit(*twin);
    }
    return columns;
}

bool Px4LogView::export_csv(const Figure&             figure,
                            const std::string&        path,
                            std::string&              error,
                            Px4CsvExportStats*        stats,
                            std::vector<std::string>* skipped) const
{
    std::vector<Px4CsvColumn> columns;
    for (CsvColumn& col : csv_columns(figure, skipped))
    {
        const PlottedField& f = col.field;
        Px4CsvColumn        c;
        c.name = std::move(col.header);
        if (!fields_.read(f.topic, f.path, -1, f.multi_id, c.t, c.v))
        {
            error = "Cannot read " + c.name;
            return false;
        }
        for (double& t : c.t)
            t -= offset_;
        if (f.scale != 1.0)
            for (double& v : c.v)
                v *= f.scale;
        columns.push_back(std::move(c));
    }
    if (columns.empty())
    {
        error = "No field of this log is plotted in the current figure";
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Cannot write " + path;
        return false;
    }
    Px4CsvExportStats s;
    const bool        ok = px4_write_csv(std::move(columns), {}, out, s, error);
    if (!px4_close_csv(out, path, ok, error))
        return false;
    if (stats)
        *stats = s;
    return true;
}

// ─── UI ──────────────────────────────────────────────────────────────────

ULogFilePanel& Px4LogView::panel()
{
    if (!panel_)
        panel_ = std::make_unique<ULogFilePanel>(index_.ulog(), fields_);
    return *panel_;
}

std::vector<SubplotGroup> capture_px4_layout(const Figure&         figure,
                                             const Px4LogView*     log,
                                             const Px4LogView*     comparison,
                                             const DescribeLiveFn& live)
{
    std::vector<SubplotGroup> groups;
    for (const auto& axp : figure.axes())
    {
        if (!axp)
            continue;
        if (const SubplotGroup* derived = log ? log->derived_group(*axp) : nullptr)
        {
            groups.push_back(*derived);
            continue;
        }
        SubplotGroup group;
        const auto   visit = [&](const Axes& holder, bool right)
        {
            for (const auto& sp : holder.series())
            {
                AutoPlotField                   f;
                const Px4LogView::PlottedField* from = log ? log->plotted_field(sp.get()) : nullptr;
                if (!from && comparison)
                {
                    from     = comparison->plotted_field(sp.get());
                    f.log_id = from ? 1 : 0;
                }
                if (from)
                {
                    f.topic    = from->topic;
                    f.field    = from->path;
                    f.multi_id = from->multi_id;
                    f.scale    = from->scale;
                }
                else if (!live || !live(*sp, f))
                    continue;
                f.label      = sp->label();
                f.right_axis = right;
                if (const auto* line = dynamic_cast<const LineSeries*>(sp.get()))
                    f.steps = line->draw_style() == DrawStyle::StepsPost;
                group.fields.push_back(std::move(f));
            }
        };
        visit(*axp, false);
        group.title  = axp->title();
        group.ylabel = axp->ylabel();
        if (const Axes* twin = axp->twin())
        {
            visit(*twin, true);
            group.ylabel_right = twin->ylabel();
        }
        if (!group.fields.empty())
            groups.push_back(std::move(group));
    }
    return groups;
}

}   // namespace spectra::px4
