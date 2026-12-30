// px4_log_file_view.cpp — the PX4 add-on's ULog view in the Log Browser.

#include "adapters/px4/ui/px4_log_file_view.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <fstream>
#include <limits>
#include <unordered_set>
#include <utility>

#include "adapters/px4/ui/control_flow.hpp"
#include "adapters/px4/logs/px4_derived.hpp"
#include "adapters/px4/logs/px4_instances.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/ulog_file_panel.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "ui/data/xy_plot.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/overlay/canvas_overlay_layer.hpp"
#include "ui/overlay/crosshair_mapping.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::px4
{

namespace
{
// Seconds on each side of a message the plots are zoomed to.
constexpr double kZoomHalfWidth = 10.0;
}   // namespace

Px4LogFileView::Px4LogFileView(ui::logs::LogBrowserPanel& panel,
                               const logs::ULogLogReader& reader,
                               uint32_t                   file_id,
                               std::string                name,
                               std::string                source,
                               std::string                presets_dir,
                               Live                       live)
    : browser_(panel), view_(reader), file_id_(file_id), name_(std::move(name)),
      presets_dir_(std::move(presets_dir)), live_(std::move(live))
{
    ULogFilePanel& ulog = view_.panel();
    ulog.set_drag_source_id(file_id_);
    ulog.set_primary_name(name_);
    view_.set_file(std::move(source));
    // One search box: the browser's own filters the log's topic tree too.
    ulog.set_external_filter(browser_.filter());
    ulog.set_field_callback(
        [this](const std::string& topic,
               const std::string& field,
               int                array_idx,
               uint8_t            multi_id,
               uint8_t            log_id,
               bool               new_subplot)
        {
            const std::string path =
                array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
            Px4LogFileView* from = log_id != 0 ? comparison() : this;
            if (!from)
                return;
            from->edit(new_subplot ? draw_figure_ : nullptr,
                       nullptr,
                       "Plot field",
                       [&]
                       {
                           if (new_subplot)
                               from->plot_field_in_new_subplot(topic, path, multi_id, draw_figure_);
                           else
                               from->plot_field(topic, path, multi_id);
                       });
        });
    ulog.set_new_subplot_supported(true);
    ulog.set_seek_callback(
        [this](double t, bool zoom)
        {
            if (draw_figure_)
                center_on(*draw_figure_, t, zoom ? kZoomHalfWidth : 0.0);
        });
}

Px4LogFileView::~Px4LogFileView() = default;

void Px4LogFileView::edit(const Figure*                figure,
                          const Axes*                  target,
                          const std::string&           label,
                          const std::function<void()>& plot)
{
    view_.hold_marks(true);
    browser_.edit(figure, target, label, plot);
    view_.hold_marks(false);
}

LineSeries* Px4LogFileView::plot_field(const std::string& topic,
                                       const std::string& path,
                                       uint8_t            multi_id,
                                       Axes*              target)
{
    Axes* ax = browser_.axes_for(target);
    if (!ax)
    {
        browser_.set_status("No plot to add " + topic + "." + path + " to", true);
        return nullptr;
    }
    if (const auto* file = browser_.find_file(file_id_);
        file && file->reader && browser_.takes_z(*ax))
    {
        // It is the z of the curves there.
        const auto field = file->reader->find_field(
            multi_id == 0 ? topic : topic + "[" + std::to_string(multi_id) + "]",
            path);
        if (field)
        {
            browser_.plot_z(file_id_, *field, *ax);
            return nullptr;
        }
    }
    if (shows_xy(*ax))
    {
        browser_.set_status(
            "The x of that plot is no time: plot " + topic + "." + path + " in a new subplot",
            true);
        return nullptr;
    }
    // One set of flight modes per plot: that of the log it shows already.
    bool                   other = false;
    Px4LogView::FieldStyle style;
    const auto             linked = ax->shared_x_axes();
    for (const auto& f : browser_.files())
    {
        const Px4LogFileView* v = find_px4_file_view(browser_, f.id);
        if (!v || v == this)
            continue;
        // The plots linked to it show the time of that log too.
        if (std::any_of(linked.begin(),
                        linked.end(),
                        [v](const Axes* a) { return v->view_.decorates(*a); }))
            style.keep_time = true;
        if (!v->view_.decorates(*ax))
            continue;
        other = style.keep_time = true;
        for (const Axes* holder : std::initializer_list<const Axes*>{ax, ax->twin()})
            if (holder)
                for (const auto& s : holder->series())
                    if (const auto* shown = v->view_.plotted_field(s.get());
                        shown && shown->topic == topic && shown->path == path)
                        style.pair = s.get();
    }
    style.decorate = !other;
    if (other)
        style.label = kComparisonPrefix + px4_default_field_label(topic, path, multi_id);
    std::string error;
    LineSeries* line = view_.plot_field(*ax, topic, path, multi_id, error, style);
    if (!line)
    {
        browser_.set_status(error, true);
        return nullptr;
    }
    // Without the points that only break the line.
    const auto samples = std::count_if(line->y_data().begin(),
                                       line->y_data().end(),
                                       [](float y) { return !std::isnan(y); });
    browser_.set_status("Plotted " + line->label() + " (" + std::to_string(samples) + " samples)"
                            + (ax->title().empty() ? std::string() : " in " + ax->title()),
                        false);
    return line;
}

LineSeries* Px4LogFileView::plot_field_in_new_subplot(const std::string& topic,
                                                      const std::string& path,
                                                      uint8_t            multi_id,
                                                      Figure*            figure)
{
    Axes* ax = new_subplot(figure, figure_title(topic));
    return ax ? plot_field(topic, path, multi_id, ax) : nullptr;
}

Axes* Px4LogFileView::new_subplot(Figure* figure, const std::string& title)
{
    if (!figure)
        figure = browser_.new_figure(title);
    if (!figure)
    {
        browser_.set_status("No figure to plot in", true);
        return nullptr;
    }
    Axes* ax = empty_subplot(*figure);
    if (ax)
        new_subplot_ = ax->instance_id();
    else
        browser_.set_status("This figure takes no further plots", true);
    return ax;
}

size_t Px4LogFileView::plot_payload(const Px4FieldDragPayload& payload, Axes* target)
{
    if (payload.log_id != 0)
    {
        // Dragged from the comparison log's topics.
        Px4LogFileView*     other = comparison();
        Px4FieldDragPayload own   = payload;
        own.log_id                = 0;
        return other ? other->plot_payload(own, target) : 0;
    }
    // The payload buffers are always NUL-terminated.
    const std::string topic(payload.topic);
    const std::string field(payload.field);
    if (payload.live || topic.empty())
        return 0;

    std::vector<std::string> paths;
    if (!field.empty())
        paths.push_back(
            payload.array_idx >= 0 ? field + "[" + std::to_string(payload.array_idx) + "]" : field);
    else
        paths = view_.fields().topic_fields(topic, payload.multi_id);
    if (paths.empty())
    {
        browser_.set_status("Topic " + topic + " has no fields to plot", true);
        return 0;
    }

    size_t added = 0;
    edit(nullptr,
         target,
         paths.size() > 1 ? "Plot topic" : "Plot field",
         [&]
         {
             // One axes for all of them: a drop on the welcome screen creates one figure.
             Axes* ax = browser_.axes_for(target);
             if (!ax)
                 browser_.set_status("No plot to add " + topic + " to", true);
             for (const auto& p : paths)
                 if (ax && plot_field(topic, p, payload.multi_id, ax))
                     ++added;
         });
    if (added > 1)
        browser_.set_status("Plotted " + std::to_string(added) + " fields of " + topic, false);
    return added;
}

std::vector<std::string> Px4LogFileView::preset_names() const
{
    std::vector<std::string> names;
    for (const auto& p : builtin_presets())
        names.push_back(p.name);
    for (auto& n : list_preset_files(presets_dir_))
        if (std::find(names.begin(), names.end(), n) == names.end())
            names.push_back(std::move(n));
    return names;
}

namespace
{
std::string layout_text(std::vector<SubplotGroup> groups)
{
    Px4Session s;
    s.groups = std::move(groups);
    return s.to_json_text();
}

Axes* axes_with_id(const Figure& figure, std::uint64_t id)
{
    for (const auto& ax : figure.axes())
        if (ax && ax->instance_id() == id)
            return ax.get();
    return nullptr;
}
}   // namespace

bool Px4LogFileView::apply_preset(const std::string& name, Figure* into)
{
    // A preset saved under a built-in name (from spectra-px4) replaces it.
    Px4Session      s;
    std::string     error;
    std::error_code ec;
    const auto      saved  = std::filesystem::path(presets_dir_) / (name + ".json");
    bool            loaded = false;
    if (!presets_dir_.empty() && std::filesystem::is_regular_file(saved, ec))
        loaded = s.load(saved.string(), error);
    else if (const BuiltinPreset* b = find_builtin_preset(name))
        loaded = s.from_json_text(b->json, error);
    else
        error = "no such preset";
    if (!loaded)
    {
        browser_.set_status("Could not load preset " + name + ": " + error, true);
        return false;
    }

    if (show_drawn(name, layout_text(s.groups)))
        return true;
    return draw_layout(name, std::move(s.groups), into);
}

bool Px4LogFileView::show_drawn(const std::string& name, const std::string& request)
{
    const auto it = drawn_.find(name);
    if (it == drawn_.end() || it->second.request != request || it->second.compare_id != compare_id_)
        return false;
    for (const Figure* figure : browser_.figures())
    {
        if (figure != it->second.figure)
            continue;
        const LoadingLayout* loading = loading_in(*figure);
        const bool           same    = loading ? loading->name == name
                                               : !it->second.layout.empty()
                                        && layout_text(layout_of(*figure)) == it->second.layout;
        if (!same || !browser_.show_figure(*figure))
            return false;
        browser_.set_status(name + " is open already", false);
        return true;
    }
    return false;
}

std::string Px4LogFileView::figure_title(const std::string& what) const
{
    return browser_.files().size() > 1 ? what + " - " + name_ : what;
}

bool Px4LogFileView::draw_layout(const std::string&        name,
                                 std::vector<SubplotGroup> groups,
                                 Figure*                   into)
{
    Px4LogFileView* const other = comparison();
    // Nothing to draw: say so without leaving an empty figure behind.
    const auto holds = [](const Px4LogFields& log)
    {
        return [&log](const std::string& topic, uint8_t multi_id, const std::string& path)
        { return log.has_field(topic, multi_id, path); };
    };
    const auto best = [](const Px4LogFields& log)
    { return [&log](const std::string& topic) { return log.best_instance(topic); }; };
    const HasFieldFn nothing = [](const std::string&, uint8_t, const std::string&)
    { return false; };
    {
        std::vector<SubplotGroup> probe = groups;
        expand_changing_fields(probe, view_.fields(), other ? &other->view_.fields() : nullptr);
        resolve_preset_fields(
            probe,
            holds(view_.fields()),
            /*drop_missing=*/true,
            other ? HasFieldFn(holds(other->view_.fields())) : nothing,
            best(view_.fields()),
            other ? BestInstanceFn(best(other->view_.fields())) : BestInstanceFn());
        if (probe.empty())
        {
            browser_.set_status(name_ + " has none of the fields of preset " + name, true);
            return false;
        }
    }

    Figure* figure = into ? into : browser_.new_figure(figure_title(name));
    if (!figure)
    {
        browser_.set_status("No figure to draw preset " + name + " in", true);
        return false;
    }
    drawn_[name]        = {figure, layout_text(groups), {}, compare_id_};
    const auto new_page = [&]
    {
        if (!figure->axes().empty() && figure->axes().front())
            new_pages_.push_back({figure->axes().front()->instance_id()});
    };
    if (reads_in_background(other))
    {
        start_layout(name, *figure, std::move(groups), other);
        new_page();
        return true;
    }
    report_layout(
        name,
        view_.plot_preset(*figure, std::move(groups), other ? &other->view_ : nullptr, live_.plot));
    new_page();
    drawn_[name].layout = layout_text(layout_of(*figure));
    return true;
}

void Px4LogFileView::report_layout(const std::string& name, const Px4PresetPlot& out)
{
    std::string msg = name + ": " + std::to_string(out.groups) + " plots";
    if (!out.missing.empty())
        msg += ", " + std::to_string(out.missing.size())
               + (out.missing.size() == 1 ? " field" : " fields") + " not in this log"
               + px4_name_list(out.missing);
    if (!out.no_values.empty())
        msg += ", no values in this log for " + std::to_string(out.no_values.size())
               + (out.no_values.size() == 1 ? " line" : " lines") + px4_name_list(out.no_values);
    if (!out.warnings.empty())
        msg += ". " + out.warnings.front();
    browser_.set_status(std::move(msg), false);
}

// ─── Layouts read in the background ──────────────────────────────────────

bool Px4LogFileView::reads_in_background(const Px4LogFileView* other) const
{
    // Without the list of figures nobody can tell whether the figure is still there.
    if (!browser_.can_list_figures())
        return false;
    const auto large = [this](uint32_t id)
    {
        const auto*     file = browser_.find_file(id);
        std::error_code ec;
        const auto      size = file ? std::filesystem::file_size(file->path, ec) : 0;
        return file && !ec && size >= browser_.background_bytes();
    };
    return large(file_id_) || (other && large(other->file_id_));
}

void Px4LogFileView::start_layout(const std::string&        name,
                                  Figure&                   figure,
                                  std::vector<SubplotGroup> groups,
                                  Px4LogFileView*           other)
{
    LoadingLayout l;
    l.name   = name;
    l.groups = px4_plan_layout(
        std::move(groups),
        Px4PlotSources{&view_.fields(), other ? &other->view_.fields() : nullptr, live_.plot},
        l.out.missing,
        &l.out.warnings);
    l.compare_id = other ? other->file_id_ : 0;
    if (const auto span = px4_log_time_span(view_.fields().reader()))
        l.span = {span->first_s, span->last_s};
    const std::vector<Axes*> axes = make_px4_subplots(figure, l.groups);
    view_.expect(figure, axes, l.groups);
    for (size_t i = 0; i < axes.size(); ++i)
    {
        l.axes.push_back(axes[i]->instance_id());
        l.places.push_back(i);
    }
    l.drawn.resize(axes.size());
    start_reading(l, other);
    browser_.set_status("Loading " + name + "...", false);
    loading_.push_back(std::move(l));
}

void Px4LogFileView::start_reading(LoadingLayout& l, Px4LogFileView* other)
{
    std::vector<SubplotGroup> wanted;
    for (const size_t place : l.places)
        wanted.push_back(l.groups[place]);
    std::optional<Px4LayoutLoader::Log> second;
    if (other)
        second = Px4LayoutLoader::Log{other->view_.fields(), other->view_.lease()};
    l.loader =
        std::make_unique<Px4LayoutLoader>(std::move(wanted),
                                          Px4LayoutLoader::Log{view_.fields(), view_.lease()},
                                          std::move(second),
                                          live_.wake);
}

Figure* Px4LogFileView::figure_of(const LoadingLayout& l) const
{
    for (Figure* figure : browser_.figures())
        for (const std::uint64_t id : l.axes)
            if (axes_with_id(*figure, id))
                return figure;
    return nullptr;
}

const Px4LogFileView::LoadingLayout* Px4LogFileView::loading_in(const Figure& figure) const
{
    for (const LoadingLayout& l : loading_)
        for (const std::uint64_t id : l.axes)
            if (axes_with_id(figure, id))
                return &l;
    return nullptr;
}

bool Px4LogFileView::draw_ready(LoadingLayout& l, Figure& figure, bool all)
{
    view_.update(figure);   // a new time origin, when the figure is not on screen
    Px4LogFileView* const other =
        l.compare_id ? find_px4_file_view(browser_, l.compare_id) : nullptr;
    bool drew = false;
    while (auto ready = l.loader->take())
    {
        const size_t        place = l.places[ready->group];
        const SubplotGroup& group = l.groups[place];
        Px4GroupData&       data  = ready->data;
        l.drawn[place]            = true;
        Axes* ax                  = axes_with_id(figure, l.axes[place]);
        if (!ax)
            continue;   // the subplot was removed
        if (!other)
            std::erase_if(data.lines,
                          [&](const auto& line) { return group.fields[line.field].log_id != 0; });
        const bool          any = data.any;
        const Px4PresetPlot out =
            view_.add_group(*ax, group, std::move(data), other ? &other->view_ : nullptr);
        l.out.groups += out.groups;
        l.out.missing.insert(l.out.missing.end(), out.missing.begin(), out.missing.end());
        l.out.no_values.insert(l.out.no_values.end(), out.no_values.begin(), out.no_values.end());
        l.out.warnings.insert(l.out.warnings.end(), out.warnings.begin(), out.warnings.end());
        bool live = false;
        if (live_.plot)
            for (const AutoPlotField& f : group.fields)
                if (f.live)
                {
                    live_.plot(*ax, f);
                    live = true;
                }
        if (!any && !live)
            ax->title(group.title + " - no valid samples");
        drew = true;
        if (!all)
            break;   // one per frame: the window goes on
    }
    return drew;
}

void Px4LogFileView::finish_layout(LoadingLayout& l, Figure& figure)
{
    // From the whole log to the samples, unless the user has moved the view meanwhile.
    const double tolerance = 1e-6 * std::max(1.0, l.span.max - l.span.min);
    for (size_t i = 0; i < l.axes.size(); ++i)
    {
        Axes* ax = axes_with_id(figure, l.axes[i]);
        if (!ax || !view_.decorates(*ax))
            continue;
        const auto xl = ax->explicit_xlim();
        if (xl && std::abs(xl->min + view_.time_offset() - l.span.min) < tolerance
            && std::abs(xl->max + view_.time_offset() - l.span.max) < tolerance)
            ax->clear_xlim();
    }
    if (const Px4LogFileView* other = comparison())
        view_.show_own_time(figure, other->view_);
    if (const auto it = drawn_.find(l.name); it != drawn_.end() && it->second.figure == &figure)
        it->second.layout =
            layout_text(capture_px4_layout(figure,
                                           &view_,
                                           comparison() ? &comparison()->view_ : nullptr,
                                           live_.describe));
    report_layout(l.name, l.out);
}

bool Px4LogFileView::poll_layouts()
{
    std::erase_if(stopped_, [](const auto& loader) { return loader->finished(); });
    bool drew = std::exchange(redraw_, false);
    for (size_t i = 0; i < loading_.size();)
    {
        LoadingLayout& l      = loading_[i];
        Figure* const  figure = figure_of(l);
        if (!figure)
        {
            // Closed by the user.
            l.loader->cancel();
            stopped_.push_back(std::move(l.loader));
            loading_.erase(loading_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        const bool finished = l.loader->finished();   // before the last look
        drew |= draw_ready(l, *figure, /*all=*/false);
        if (!finished)
        {
            ++i;
            continue;
        }
        l.places.clear();
        for (size_t g = 0; g < l.groups.size(); ++g)
            if (!l.drawn[g])
                l.places.push_back(g);
        if (!l.places.empty() && l.compare_id != 0)
        {
            // The log compared with was closed: the rest is this log's alone.
            l.compare_id = 0;
            for (SubplotGroup& g : l.groups)
                std::erase_if(g.fields, [](const AutoPlotField& f) { return f.log_id != 0; });
            start_reading(l, nullptr);
            ++i;
            continue;
        }
        finish_layout(l, *figure);
        loading_.erase(loading_.begin() + static_cast<std::ptrdiff_t>(i));
        drew = true;
    }
    return drew;
}

void Px4LogFileView::finish_loading(const Figure& figure)
{
    while (const LoadingLayout* l = loading_in(figure))
    {
        l->loader->wait();
        poll_layouts();   // takes a group, or ends it
    }
}

std::vector<SubplotGroup> Px4LogFileView::layout_of(const Figure& figure) const
{
    // What it will show.
    if (const LoadingLayout* l = loading_in(figure))
    {
        std::vector<SubplotGroup> keys;
        for (const SubplotGroup& g : l->groups)
            keys.push_back(px4_group_keys(g));
        return keys;
    }
    const Px4LogFileView* other = comparison();
    return capture_px4_layout(figure, &view_, other ? &other->view_ : nullptr, live_.describe);
}

bool Px4LogFileView::save_preset(const std::string& name, const Figure& figure)
{
    const std::string clean = sanitize_preset_name(name);
    if (clean.empty())
    {
        browser_.set_status("Enter a name for the preset", true);
        return false;
    }
    Px4Session s;   // a preset is a layout, not a log
    s.groups = layout_of(figure);
    if (s.groups.empty())
    {
        browser_.set_status("The current figure shows no field of " + name_, true);
        return false;
    }
    std::string error;
    if (presets_dir_.empty()
        || !s.save((std::filesystem::path(presets_dir_) / (clean + ".json")).string(), error))
    {
        browser_.set_status("Could not save preset " + clean + ": " + error, true);
        return false;
    }
    browser_.set_status("Saved preset " + clean, false);
    return true;
}

bool Px4LogFileView::rename_preset(const std::string& from, const std::string& to)
{
    const std::string clean = sanitize_preset_name(to);
    if (clean == from)
        return true;
    const auto names = list_preset_files(presets_dir_);
    if (clean.empty() || std::find(names.begin(), names.end(), clean) != names.end())
    {
        browser_.set_status("Pick a name no other preset has", true);
        return false;
    }
    const std::filesystem::path dir(presets_dir_);
    std::error_code             ec;
    std::filesystem::rename(dir / (from + ".json"), dir / (clean + ".json"), ec);
    browser_.set_status(ec ? "Could not rename preset " + from + ": " + ec.message()
                           : "Renamed preset " + from + " to " + clean,
                        static_cast<bool>(ec));
    return !ec;
}

bool Px4LogFileView::delete_preset(const std::string& name)
{
    const auto names = list_preset_files(presets_dir_);
    if (std::find(names.begin(), names.end(), name) == names.end())
        return false;
    const auto  path = std::filesystem::path(presets_dir_) / (name + ".json");
    std::string text;
    if (std::ifstream in(path, std::ios::binary); in)
        text.assign(std::istreambuf_iterator<char>(in), {});
    std::error_code ec;
    const bool      gone = std::filesystem::remove(path, ec);
    if (gone)
        deleted_preset_ = {name, std::move(text)};
    browser_.set_status(gone ? "Deleted preset " + name + " (Preset > Delete restores it)"
                             : "Could not delete preset " + name,
                        !gone);
    return gone;
}

bool Px4LogFileView::restore_preset()
{
    const auto& [name, text] = deleted_preset_;
    const auto      path     = std::filesystem::path(presets_dir_) / (name + ".json");
    std::error_code ec;
    if (name.empty() || std::filesystem::exists(path, ec))
        return false;
    std::ofstream out(path, std::ios::binary);
    out << text;
    out.close();
    if (!out)
    {
        browser_.set_status("Could not restore preset " + name, true);
        return false;
    }
    browser_.set_status("Restored preset " + name, false);
    deleted_preset_ = {};
    return true;
}

// ─── Time origin ─────────────────────────────────────────────────────────

std::optional<double> Px4LogFileView::origin_offset(TimeOrigin origin) const
{
    // Kept: UTC reads the GPS topic, and the menu asks in every frame.
    auto it = origin_offsets_.find(origin);
    if (it == origin_offsets_.end())
        it =
            origin_offsets_
                .emplace(origin, origin_offset_s(view_.fields().reader(), view_.timeline(), origin))
                .first;
    return it->second;
}

bool Px4LogFileView::has_time_origin(TimeOrigin origin) const
{
    return origin_offset(origin).has_value();
}

bool Px4LogFileView::set_time_origin(TimeOrigin origin)
{
    if (!has_time_origin(origin))
    {
        browser_.set_status(
            name_
                + (origin == TimeOrigin::Arming ? " has no arming event"
                                                : " has no GPS sample with a UTC time"),
            true);
        return false;
    }
    origin_ = origin;
    apply_time_offset();
    return true;
}

void Px4LogFileView::set_manual_offset(double seconds)
{
    view_.set_time_shift(std::isfinite(seconds) ? -seconds : 0.0);
    apply_time_offset();
}

void Px4LogFileView::apply_time_offset()
{
    view_.set_time_origin(
        origin_offset(origin_).value_or(0.0),
        origin_ == TimeOrigin::Boot ? "Time (s)" : time_origin_axis_label(origin_),
        origin_ == TimeOrigin::Utc);
    view_.panel().set_time_offset(view_.time_offset(), origin_ == TimeOrigin::Utc);
}

// ─── Comparison ──────────────────────────────────────────────────────────

Px4LogFileView* Px4LogFileView::comparison() const
{
    return compare_id_ == 0 ? nullptr : find_px4_file_view(browser_, compare_id_);
}

bool Px4LogFileView::set_comparison(uint32_t file_id, Figure* figure)
{
    if (file_id == file_id_)
        return false;
    if (figure)
        finish_loading(*figure);
    // The fields of the log compared so far leave the plots of this log.
    if (Px4LogFileView* old = comparison(); old && figure)
        for (auto& ax : figure->axes_mut())
        {
            if (!ax || !view_.decorates(*ax))
                continue;
            for (Axes* holder : {ax.get(), ax->twin()})
            {
                if (!holder)
                    continue;
                std::vector<Series*> gone;
                for (const auto& s : holder->series())
                    if (old->view_.plotted_field(s.get()))
                        gone.push_back(s.get());
                remove_series_from(*holder, gone);
            }
        }
    // Back to fitting by itself, when it shows no more than its own log.
    if (figure && file_id == 0)
        for (Axes* ax : view_.time_axes(*figure))
            if (ax->explicit_xlim())
            {
                AxisLimits x;
                AxisLimits y;
                ax->fitted_limits(x, y);
                if (same_limits(ax->x_limits(), x))
                    ax->clear_xlim();
            }
    compare_id_           = file_id;
    Px4LogFileView* other = comparison();
    if (figure)
        for (auto& ax : figure->axes_mut())
            if (ax)
                view_.compare_group(*ax, other ? &other->view_ : nullptr);
    if (!other)
    {
        compare_id_ = 0;
        return file_id == 0;
    }
    if (figure)
        for (Axes* ax : view_.time_axes(*figure))
            for (Axes* holder : {ax, ax->twin()})
            {
                if (!holder)
                    continue;
                struct Wanted
                {
                    Px4LogView::PlottedField field;
                    const Series*            line;
                };
                std::vector<Wanted> wanted;
                for (const auto& s : holder->series())
                    if (const auto* f = view_.plotted_field(s.get()))
                        wanted.push_back({*f, s.get()});
                for (const Wanted& w : wanted)
                {
                    const uint8_t id = other->view_.fields().best_instance(w.field.topic);
                    std::string   error;
                    if (other->view_.fields().has_field(w.field.topic, id, w.field.path))
                        other->view_.plot_field(*holder,
                                                w.field.topic,
                                                w.field.path,
                                                id,
                                                error,
                                                {.label     = kComparisonPrefix + w.line->label(),
                                                 .scale     = w.field.scale,
                                                 .decorate  = false,
                                                 .keep_time = true,
                                                 .pair      = w.line});
                }
            }
    browser_.set_status("Comparing " + name_ + " with " + other->name_, false);
    return true;
}

bool Px4LogFileView::align_at_arming()
{
    Px4LogFileView* other = comparison();
    if (!other)
    {
        browser_.set_status("Open a second ULog to compare with first", true);
        return false;
    }
    if (!has_time_origin(TimeOrigin::Arming))
        return set_time_origin(TimeOrigin::Arming);   // says why
    if (!other->set_time_origin(TimeOrigin::Arming))
        return false;
    other->set_manual_offset(0.0);
    set_manual_offset(0.0);
    return set_time_origin(TimeOrigin::Arming);
}

void Px4LogFileView::sync_comparison()
{
    Px4LogFileView* other = comparison();
    const uint32_t  now   = other ? compare_id_ : 0;
    if (now == shown_compare_)
        return;
    compare_id_ = shown_compare_ = now;
    if (other)
        view_.panel().set_comparison(&other->view_.fields().reader(),
                                     &other->view_.fields(),
                                     other->name_);
    else
        view_.panel().set_comparison(nullptr, nullptr, {});
}

// ─── Derived plots ───────────────────────────────────────────────────────

bool Px4LogFileView::add_formula(const std::string& label,
                                 const std::string& expression,
                                 Figure*            figure,
                                 std::string&       error)
{
    const size_t first = expression.find_first_not_of(" \t");
    if (first == std::string::npos)
    {
        error = "Enter a formula";
        return false;
    }
    const std::string text =
        expression.substr(first, expression.find_last_not_of(" \t") - first + 1);
    std::vector<double> times;
    std::vector<double> values;
    if (!view_.fields().evaluate_formula_text(text, times, values, error))
        return false;
    // Without a label the plot names the fields, not the whole expression.
    const std::string name = label.empty() ? formula_short_label(text) : label;
    bool              done = false;
    edit(figure,
         nullptr,
         "Plot formula",
         [&]
         {
             Axes* ax = new_subplot(figure, figure_title(name));
             if (!ax)
             {
                 error = browser_.status();
                 return;
             }
             if (!view_.plot_field(*ax, kFormulaTopic, text, 0, error, {name}))
                 return;
             ax->title(name);
             ax->ylabel(name);
             ax->grid(true);
             done = true;
         });
    if (done)
        browser_.set_status("Plotted " + name, false);
    return done;
}

bool Px4LogFileView::add_trajectory(Figure* figure)
{
    if (!view_.fields().has_field("vehicle_local_position",
                                  view_.fields().best_instance("vehicle_local_position"),
                                  "x"))
    {
        browser_.set_status(name_ + " has no vehicle_local_position", true);
        return false;
    }
    if (figure)
        for (const auto& ax : figure->axes())
            if (const SubplotGroup* g = ax ? view_.derived_group(*ax) : nullptr;
                g && g->kind == SubplotKind::Trajectory)
            {
                browser_.set_status("The trajectory is shown already", false);
                return true;
            }
    Axes* ax = nullptr;
    edit(figure,
         nullptr,
         "Plot trajectory",
         [&]
         {
             ax = new_subplot(figure, figure_title("Trajectory"));
             if (ax)
                 view_.plot_group(*ax, px4_trajectory_group(view_.fields()));
         });
    if (ax)
        browser_.set_status("Plotted the trajectory of " + name_, false);
    return ax != nullptr;
}

bool Px4LogFileView::export_csv(const Figure& figure, const std::string& path)
{
    finish_loading(figure);
    std::string              error;
    Px4CsvExportStats        stats;
    std::vector<std::string> skipped;
    if (!view_.export_csv(figure, path, error, &stats, &skipped))
    {
        browser_.set_status("CSV export failed: " + error, true);
        return false;
    }
    std::string text = "Wrote " + std::to_string(stats.rows) + " rows of "
                       + std::to_string(stats.columns) + " fields to "
                       + std::filesystem::path(path).filename().string();
    for (size_t i = 0; i < skipped.size() && i < 3; ++i)
        text += (i == 0 ? ". Not of this log, left out: " : ", ") + skipped[i];
    if (skipped.size() > 3)
        text += " and " + std::to_string(skipped.size() - 3) + " more";
    browser_.set_status(text, false);
    return true;
}

bool Px4LogFileView::center_on(Figure& figure, double t, double half_width)
{
    if (!view_.center_on(figure, t, half_width))
    {
        browser_.set_status("No plot of " + name_ + " in the current figure", true);
        return false;
    }
    return true;
}

void Px4LogFileView::field_plotted(Axes& ax, LineSeries& line, const spectra::logs::LogField& field)
{
    // A ULog field read through the generic reader (e.g. from the data
    // sidebar): the log's flight modes and events go on the axes, and the
    // field counts for CSV export.
    auto [topic, multi_id] = Px4LogFields::split_topic_key(field.topic);
    std::vector<double> times;
    std::vector<double> values;
    if (view_.fields().read(topic, field.path, -1, multi_id, times, values))
        set_field_samples(line,
                          view_.fields(),
                          std::move(times),
                          std::move(values),
                          angle_full_turn(topic, field.path));
    view_.adopt(ax, line, std::move(topic), field.path, multi_id);
}

void Px4LogFileView::update_figure(Figure& figure)
{
    view_.update(figure);
    view_.panel().set_time_offset(view_.time_offset(), origin_ == TimeOrigin::Utc);
#ifdef SPECTRA_USE_IMGUI
    fit_columns(figure);
    if (new_subplot_ != 0 && ImGui::GetCurrentContext()
        && scroll_to_subplot(figure, new_subplot_, ui::figure_area(&figure)))
    {
        new_subplot_ = 0;
        redraw_      = true;   // seen in the next frame
    }
#endif
}

void Px4LogFileView::fit_columns(Figure& figure)
{
#ifdef SPECTRA_USE_IMGUI
    if (new_pages_.empty() || figure.axes().empty() || !figure.axes().front()
        || !ImGui::GetCurrentContext())
        return;
    const auto page = std::find_if(new_pages_.begin(),
                                   new_pages_.end(),
                                   [id = figure.axes().front()->instance_id()](const NewPage& p)
                                   { return p.axes == id; });
    if (page == new_pages_.end())
        return;
    redraw_           = true;
    const float width = ui::figure_area(&figure).w;
    // In the first frames of a window its panels are not in their places yet.
    if (width != page->width)
        *page = {page->axes, width, 0};
    if (++page->frames < 3)
        return;
    fit_px4_columns(figure, width);
    new_pages_.erase(page);
#else
    (void)figure;
#endif
}

namespace
{
struct ClosedLogPlots final : ui::logs::LogFileView::PlotState
{
    std::shared_ptr<Px4LogView::Plots> plots;
    TimeOrigin                         origin        = TimeOrigin::Boot;
    double                             manual_offset = 0.0;
    uint32_t                           compare_id    = 0;
};
}   // namespace

void Px4LogFileView::take_place_of(LogFileView& old)
{
    auto* other = dynamic_cast<Px4LogFileView*>(&old);
    if (!other)
        return;
    view_.set_show_modes(other->view_.show_modes());
    view_.set_show_events(other->view_.show_events());
    if (has_time_origin(other->origin_))
        set_time_origin(other->origin_);
    // The comparisons it was part of.
    if (other->compare_id_ != file_id_)
        compare_id_ = other->compare_id_;
    for (const auto& f : browser_.files())
        if (Px4LogFileView* view = find_px4_file_view(browser_, f.id);
            view && view != this && view->compare_id_ == other->file_id_)
            view->compare_id_ = file_id_;
}

std::unique_ptr<ui::logs::LogFileView::PlotState> Px4LogFileView::take_plot_state()
{
    auto state           = std::make_unique<ClosedLogPlots>();
    state->plots         = view_.take_plots();
    state->origin        = origin_;
    state->manual_offset = manual_offset();
    state->compare_id    = compare_id_;
    return state;
}

void Px4LogFileView::give_plot_state(std::unique_ptr<PlotState> state)
{
    auto* closed = dynamic_cast<ClosedLogPlots*>(state.get());
    if (!closed)
        return;
    view_.give_plots(*closed->plots);
    origin_     = closed->origin;
    compare_id_ = closed->compare_id;
    set_manual_offset(closed->manual_offset);
}

bool Px4LogFileView::shows(const Figure& figure) const
{
    for (const auto& f : browser_.files())
        if (const Px4LogFileView* view = find_px4_file_view(browser_, f.id);
            view && view != this && view->comparison() == this && view->has_plots_in(figure))
            return false;
    return has_plots_in(figure);
}

bool Px4LogFileView::shows_computed(const Figure& figure) const
{
    const auto computed = [this](const auto& s)
    { return view_.plotted_field(s.get()) && s->data_binding().empty(); };
    return std::ranges::any_of(
        figure.axes(),
        [&](const auto& ax)
        {
            return ax
                   && (view_.derived_group(*ax) || std::ranges::any_of(ax->series(), computed)
                       || (ax->twin() && std::ranges::any_of(ax->twin()->series(), computed)));
        });
}

bool Px4LogFileView::has_plots_in(const Figure& figure) const
{
    if (loading_in(figure))
        return true;
    return std::any_of(
        figure.axes().begin(),
        figure.axes().end(),
        [&](const auto& ax)
        {
            return ax
                   && (view_.derived_group(*ax)
                       || std::any_of(ax->series().begin(),
                                      ax->series().end(),
                                      [&](const auto& s) { return view_.plotted_field(s.get()); }));
        });
}

#ifndef SPECTRA_USE_IMGUI

void Px4LogFileView::draw(Figure*) {}

void Px4LogFileView::draw_loading_notes(const Figure&) const {}

void Px4LogFileView::draw_playhead(Figure&, double) const {}

void Px4LogFileView::draw_time_mark(Figure&) const {}

#else

void Px4LogFileView::draw_mode_names(const Figure& figure) const
{
    std::vector<const Axes*> with_modes;
    for (const auto& a : figure.axes())
        if (a && a->viewport().w >= 40.0f && !view_.mode_bands(*a).empty())
            with_modes.push_back(a.get());
    const float      font_size = ImGui::GetFontSize() * 0.85f;
    const float      strip_h   = std::floor(font_size + 3.0f);
    const Rect       area      = ui::figure_area(&figure);
    const StripPlace place     = place_mode_strip(figure, with_modes, area, strip_h);
    if (!place.axes)
        return;
    const Axes&      ax = *place.axes;
    const Rect       vp{ax.viewport().x, place.y, ax.viewport().w, strip_h};
    const AxisLimits xl = ax.x_limits();
    if (!(xl.max > xl.min))
        return;
    ImDrawList* dl   = ui::canvas_overlay_draw_list();
    ImFont*     font = ImGui::GetFont();
    if (!dl || !font)
        return;
    const ImU32 text =
        ImGui::ColorConvertFloat4ToU32(ui::to_imvec4(ui::theme().text_primary, 0.9f));
    // Not over the tab strip or a panel when the page of plots is scrolled.
    const Rect seen = ui::intersect(vp, area);
    dl->PushClipRect(ImVec2(seen.x, seen.y), ImVec2(seen.x + seen.w, seen.y + seen.h), true);
    for (const auto& [span, band] : view_.mode_bands(ax))
    {
        const double offset = view_.time_offset();
        const float  x0 =
            static_cast<float>(crosshair_mapping::data_to_screen_x(ax, span->t0 - offset));
        const float x1 =
            static_cast<float>(crosshair_mapping::data_to_screen_x(ax, span->t1 - offset));
        const float l = std::max(x0, vp.x);
        const float r = std::min(x1, vp.x + vp.w);
        if (!(r - l >= 6.0f))
            continue;
        // The band's own colour, a little stronger.
        const Color c = band->color();
        dl->AddRectFilled(ImVec2(l, vp.y),
                          ImVec2(r, vp.y + strip_h),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 0.38f)));
        const ImVec2 size = font->CalcTextSizeA(font_size,
                                                std::numeric_limits<float>::max(),
                                                0.0f,
                                                span->name.c_str());
        if (size.x + 8.0f <= r - l)   // too narrow for its name: the colour still marks it
            dl->AddText(font, font_size, ImVec2(l + 4.0f, vp.y + 1.5f), text, span->name.c_str());
    }
    dl->PopClipRect();
}

void Px4LogFileView::draw_playhead(Figure& figure, double t) const
{
    ImDrawList* dl = ui::canvas_overlay_draw_list();
    if (!dl)
        return;
    const Rect  area  = ui::figure_area(&figure);
    const ImU32 color = ImGui::ColorConvertFloat4ToU32(ui::to_imvec4(ui::theme().accent, 0.9f));
    for (const Axes* ax : view_.time_axes(figure))
    {
        const Rect seen = ui::intersect(ax->viewport(), area);
        const auto x =
            static_cast<float>(crosshair_mapping::data_to_screen_x(*ax, t - view_.time_offset()));
        if (x >= seen.x && x <= seen.x + seen.w && seen.h > 0.0f)
            dl->AddLine(ImVec2(x, seen.y), ImVec2(x, seen.y + seen.h), color, 1.5f);
    }
}

void Px4LogFileView::draw_time_mark(Figure& figure) const
{
    const std::optional<double> t  = view_.marked_time();
    ImDrawList*                 dl = t ? ui::canvas_overlay_draw_list() : nullptr;
    if (!dl)
        return;
    const Rect        area   = ui::figure_area(&figure);
    const auto&       colors = ui::theme();
    const ImU32       color  = ImGui::ColorConvertFloat4ToU32(ui::to_imvec4(colors.accent));
    const std::string label  = plot_time_text(*t - view_.time_offset(), origin_ == TimeOrigin::Utc);
    const ImVec2      size   = ImGui::CalcTextSize(label.c_str());
    const float       pad    = 0.25f * ImGui::GetFontSize();
    bool              labeled = false;
    for (const Axes* ax : view_.time_axes(figure))
    {
        const Rect seen = ui::intersect(ax->viewport(), area);
        const auto x =
            static_cast<float>(crosshair_mapping::data_to_screen_x(*ax, *t - view_.time_offset()));
        if (!(x >= seen.x && x <= seen.x + seen.w) || seen.h < 3.0f * size.y)
            continue;
        dl->AddLine(ImVec2(x, seen.y), ImVec2(x, seen.y + seen.h), color, 3.0f);
        if (std::exchange(labeled, true))
            continue;
        // On the side with room, in the first plot only.
        const bool   left = x + size.x + 4.0f * pad > seen.x + seen.w;
        const ImVec2 at(left ? x - size.x - 3.0f * pad : x + 3.0f * pad,
                        seen.y + seen.h - size.y - 3.0f * pad);
        dl->AddRectFilled(ImVec2(at.x - pad, at.y - pad),
                          ImVec2(at.x + size.x + pad, at.y + size.y + pad),
                          ImGui::ColorConvertFloat4ToU32(ui::to_imvec4(colors.bg_elevated, 0.9f)),
                          pad);
        dl->AddText(at,
                    ImGui::ColorConvertFloat4ToU32(ui::to_imvec4(colors.text_primary)),
                    label.c_str());
    }
}

void Px4LogFileView::draw_loading_notes(const Figure& figure) const
{
    const LoadingLayout* l  = loading_in(figure);
    ImDrawList*          dl = l ? ui::canvas_overlay_draw_list() : nullptr;
    if (!dl)
        return;
    const Rect   area = ui::figure_area(&figure);
    const char*  text = "Loading...";
    const ImVec2 size = ImGui::CalcTextSize(text);
    dl->PushClipRect(ImVec2(area.x, area.y), ImVec2(area.x + area.w, area.y + area.h), true);
    for (size_t i = 0; i < l->axes.size(); ++i)
    {
        const Axes* ax = l->drawn[i] ? nullptr : axes_with_id(figure, l->axes[i]);
        if (!ax)
            continue;
        const Rect& vp = ax->viewport();
        dl->AddText(ImVec2(vp.x + 0.5f * (vp.w - size.x), vp.y + 0.5f * (vp.h - size.y)),
                    ImGui::ColorConvertFloat4ToU32(ui::to_imvec4(ui::theme().text_secondary)),
                    text);
    }
    dl->PopClipRect();
}

void Px4LogFileView::draw_preset_menu(Figure* figure)
{
    for (const auto& name : preset_menu_)
        if (ImGui::MenuItem(name.c_str()))
            apply_preset(name);
    ImGui::Separator();

    ImGui::BeginDisabled(figure == nullptr);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
    const bool        enter = ImGui::InputTextWithHint("##preset_name",
                                                "Name for these plots",
                                                name_buf_,
                                                sizeof(name_buf_),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string clean = sanitize_preset_name(name_buf_);
    const bool        exists =
        std::find(saved_menu_.begin(), saved_menu_.end(), clean) != saved_menu_.end();
    ImGui::SameLine();
    // Enter never replaces a preset; the button says that it does.
    if ((ImGui::Button(exists ? "Replace" : "Save") || (enter && !exists)) && figure)
        if (save_preset(name_buf_, *figure))
            ImGui::CloseCurrentPopup();
    ImGui::EndDisabled();

    if (saved_menu_.empty() && deleted_preset_.first.empty())
        return;
    if (!saved_menu_.empty() && ImGui::BeginMenu("Rename"))
    {
        for (const auto& name : saved_menu_)
        {
            if (!ImGui::BeginMenu(name.c_str()))
                continue;
            if (rename_from_ != name)
            {
                rename_from_ = name;
                std::snprintf(label_buf_, sizeof(label_buf_), "%s", name.c_str());
            }
            if (ImGui::InputText("##rename",
                                 label_buf_,
                                 sizeof(label_buf_),
                                 ImGuiInputTextFlags_EnterReturnsTrue)
                && rename_preset(name, label_buf_))
                ImGui::CloseCurrentPopup();
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Delete"))
    {
        for (const auto& name : saved_menu_)
            if (ImGui::MenuItem(name.c_str()))
                delete_preset(name);
        if (!deleted_preset_.first.empty())
        {
            if (!saved_menu_.empty())
                ImGui::Separator();
            const std::string label = "Restore " + deleted_preset_.first;
            if (ImGui::MenuItem(label.c_str()))
                restore_preset();
        }
        ImGui::EndMenu();
    }
}

void Px4LogFileView::draw_time_menu()
{
    for (const TimeOrigin origin :
         {TimeOrigin::Boot, TimeOrigin::LogStart, TimeOrigin::Arming, TimeOrigin::Utc})
        if (ImGui::MenuItem(time_origin_name(origin),
                            nullptr,
                            origin_ == origin,
                            has_time_origin(origin)))
            set_time_origin(origin);
    ImGui::Separator();
    const bool plotted = browser_.can_shift_in_time(file_id_);
    if (ImGui::MenuItem("Shift in Time...", nullptr, false, plotted))
        browser_.shift_in_time(file_id_);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(plotted ? "Move this log against the others on the plots"
                                  : "No field of this log is plotted");
}

void Px4LogFileView::draw_compare_menu(Figure* figure)
{
    bool any = false;
    for (const auto& f : browser_.files())
    {
        if (f.id == file_id_ || !find_px4_file_view(browser_, f.id))
            continue;
        any = true;
        ImGui::PushID(static_cast<int>(f.id));
        if (ImGui::MenuItem(f.name.c_str(), nullptr, compare_id_ == f.id))
            set_comparison(compare_id_ == f.id ? 0 : f.id, figure);
        ImGui::PopID();
    }
    if (!any)
        ImGui::TextDisabled("Open a second ULog to compare with this one");
    ImGui::Separator();
    if (ImGui::MenuItem("Align both at arming", nullptr, false, comparison() != nullptr))
        align_at_arming();
}

void Px4LogFileView::draw_add_menu(Figure* figure)
{
    if (ImGui::MenuItem("Trajectory (North / East)"))
        add_trajectory(figure);
    ImGui::Separator();
    const float width = ImGui::GetFontSize() * 26.0f;
    ImGui::SetNextItemWidth(width);
    bool plot = ImGui::InputTextWithHint("Formula",
                                         "vehicle_local_position.vx * 2",
                                         formula_buf_,
                                         sizeof(formula_buf_),
                                         ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip(
            "One value for each sample of the first field. Fields of other topics are\n"
            "interpolated between their samples; states, flags and counters keep the\n"
            "value logged last.");
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo("Insert field", "topic.field", ImGuiComboFlags_HeightLarge))
    {
        for (const auto& key : view_.fields().available_topics())
        {
            const auto [topic, multi_id] = Px4LogFields::split_topic_key(key);
            if (!ImGui::TreeNode(key.c_str()))
                continue;
            for (const auto& field : view_.fields().topic_fields(topic, multi_id))
                if (ImGui::Selectable(field.c_str()))
                {
                    std::string text(formula_buf_);
                    if (!text.empty() && text.back() != ' ' && text.back() != '(')
                        text += ' ';
                    text += key + "." + field;
                    std::snprintf(formula_buf_, sizeof(formula_buf_), "%s", text.c_str());
                }
            ImGui::TreePop();
        }
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(width);
    plot |= ImGui::InputTextWithHint("Label",
                                     "optional",
                                     label_buf_,
                                     sizeof(label_buf_),
                                     ImGuiInputTextFlags_EnterReturnsTrue);
    if (!popup_error_.empty())
        ImGui::TextColored(ui::to_imvec4(ui::theme().error), "%s", popup_error_.c_str());
    if (ImGui::Button("Plot formula") || plot)
    {
        popup_error_.clear();
        if (add_formula(label_buf_, formula_buf_, figure, popup_error_))
            ImGui::CloseCurrentPopup();
    }
}

void Px4LogFileView::draw_add_button(Figure* figure)
{
    next_control("Add...");
    if (ImGui::Button("Add..."))
    {
        popup_error_.clear();
        open_menu_below("##px4_add");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Plot a formula over logged fields, or the trajectory");
    if (ImGui::BeginPopup("##px4_add"))
    {
        draw_add_menu(figure);
        ImGui::EndPopup();
    }
}

void Px4LogFileView::ask_csv_path()
{
    const std::string name = std::filesystem::path(name_).stem().string() + ".csv";
    browser_.ask_save_path(name, [chosen = csv_path_](const std::string& path) { *chosen = path; });
}

void Px4LogFileView::draw(Figure* figure)
{
    // For the callbacks the ULog panel runs while it draws (seek to a message).
    draw_figure_ = figure;
    struct ClearFigure
    {
        Figure*& f;
        ~ClearFigure() { f = nullptr; }
    } clear_figure{draw_figure_};

    sync_comparison();
    if (figure && !csv_path_->empty())
        export_csv(*figure, std::exchange(*csv_path_, {}));

    // On a small window one row of buttons, the others in a menu.
    const float  em    = ImGui::GetFontSize();
    const ImVec2 room  = ImGui::GetContentRegionAvail();
    const bool   small = room.x < 25.0f * em || room.y < 36.0f * em;

    if (ImGui::Button("Preset..."))
    {
        preset_menu_ = preset_names();
        saved_menu_  = list_preset_files(presets_dir_);
        name_buf_[0] = '\0';
        rename_from_.clear();
        open_menu_below("##px4_presets");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Draw a plot preset of this log in a new figure, or save these plots");
    if (ImGui::BeginPopup("##px4_presets"))
    {
        draw_preset_menu(figure);
        ImGui::EndPopup();
    }

    const std::string time       = std::string("Time: ") + time_origin_name(origin_);
    const bool        can_export = figure != nullptr && browser_.can_ask_save_path();
    if (small)
    {
        draw_add_button(figure);
        next_control("...");
        if (ImGui::Button("...###more"))
            open_menu_below("##px4_more");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Flight modes, events, time, comparison and export");
        if (ImGui::BeginPopup("##px4_more"))
        {
            if (ImGui::MenuItem("Flight modes", nullptr, view_.show_modes()))
                view_.set_show_modes(!view_.show_modes());
            if (ImGui::MenuItem("Events", nullptr, view_.show_events()))
                view_.set_show_events(!view_.show_events());
            if (ImGui::BeginMenu((time + "###time").c_str()))
            {
                draw_time_menu();
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Compare"))
            {
                draw_compare_menu(figure);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export CSV...", nullptr, false, can_export))
                ask_csv_path();
            ImGui::EndPopup();
        }
    }
    else
    {
        next_control("Flight modes", true);
        bool modes = view_.show_modes();
        if (ImGui::Checkbox("Flight modes", &modes))
            view_.set_show_modes(modes);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shade each flight mode on the plots of this log");
        next_control("Events", true);
        bool events = view_.show_events();
        if (ImGui::Checkbox("Events", &events))
            view_.set_show_events(events);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "Mark arming, failsafes, parameter changes, warnings and logging dropouts");

        next_control("Export CSV...");
        ImGui::BeginDisabled(!can_export);
        if (ImGui::Button("Export CSV..."))
            ask_csv_path();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(
                "Write the fields of this log plotted in the current figure to a CSV file\n"
                "as plotted (time from the time origin, converted values), one row per logged\n"
                "timestamp. Lines of another log and live lines are left out.");

        next_control(time.c_str());
        if (ImGui::Button((time + "###time").c_str()))
            open_menu_below("##px4_time");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("What time 0 is on the plots of this log");
        if (ImGui::BeginPopup("##px4_time"))
        {
            draw_time_menu();
            ImGui::EndPopup();
        }
        next_control("Compare...");
        if (ImGui::Button("Compare..."))
            open_menu_below("##px4_compare");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Draw another open ULog against this one");
        if (ImGui::BeginPopup("##px4_compare"))
        {
            draw_compare_menu(figure);
            ImGui::EndPopup();
        }
        draw_add_button(figure);
    }

    // The rest of the panel, without the headers of the files below this one.
    const auto& files = browser_.files();
    const auto  own =
        std::find_if(files.begin(), files.end(), [&](const auto& f) { return f.id == file_id_; });
    const auto  below = static_cast<float>(own == files.end() ? 0 : files.end() - own - 1);
    const float height =
        ImGui::GetContentRegionAvail().y - below * ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("##ulog_panel", ImVec2(0.0f, std::max(height, 14.0f * em)), 0);
    view_.panel().draw_tabs();
    ImGui::EndChild();
}

#endif   // SPECTRA_USE_IMGUI

ui::logs::LogFileViewFactory make_ulog_file_view_factory(std::string          presets_dir,
                                                         Px4LogFileView::Live live)
{
    if (presets_dir.empty())
        presets_dir = Px4Session::default_presets_dir();
    return [presets_dir, live](
               ui::logs::LogBrowserPanel&   panel,
               const ui::logs::LogFileInfo& file) -> std::unique_ptr<ui::logs::LogFileView>
    {
        const auto* ulog = dynamic_cast<const logs::ULogLogReader*>(file.reader);
        if (!ulog)
            return nullptr;
        return std::make_unique<Px4LogFileView>(panel,
                                                *ulog,
                                                file.id,
                                                file.name,
                                                ui::logs::log_source(file.path),
                                                presets_dir,
                                                live);
    };
}

Px4LogFileView* find_px4_file_view(const ui::logs::LogBrowserPanel& panel, uint32_t file_id)
{
    return dynamic_cast<Px4LogFileView*>(panel.file_view(file_id));
}

uint32_t main_px4_file(const ui::logs::LogBrowserPanel& panel)
{
    const auto&                  files = panel.files();
    std::unordered_set<uint32_t> compared;
    for (const auto& f : files)
        if (const Px4LogFileView* view = find_px4_file_view(panel, f.id))
            if (const Px4LogFileView* other = view->comparison())
                compared.insert(other->file_id());
    uint32_t last = 0;
    for (auto it = files.rbegin(); it != files.rend(); ++it)
    {
        if (!find_px4_file_view(panel, it->id))
            continue;
        if (!compared.contains(it->id))
            return it->id;
        if (last == 0)
            last = it->id;   // each compared with the other
    }
    return last;
}

}   // namespace spectra::px4
