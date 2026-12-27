// log_plots.cpp — see log_plots.hpp.

#include "log_plots.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/plot_style.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <utility>

#include "core/data_binding.hpp"
#include "core/figure_layout.hpp"
#include "log_browser_panel.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/transform_steps.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"

namespace spectra::ui::logs
{

namespace
{

bool is_log(const DataBinding& b)
{
    return b.scheme == BindingScheme::Ulog || b.scheme == BindingScheme::Log;
}

ReadSeriesFn field_reader(const LogBrowserPanel& logs, UlogBindingProvider* ulog)
{
    return [&logs, ulog](const std::string& uri, Series& series, Axes& axes)
    {
        // A transform that is not here would leave the curve without samples.
        std::string         error;
        std::vector<double> none_x;
        std::vector<double> none_y;
        if (const auto binding = parse_data_binding(uri);
            binding && !apply_steps(binding->steps, none_x, none_y, error))
            return BindingResult{BindingStatus::Unresolved, error};
        const BindingResolver resolver(
            nullptr,
            nullptr,
            ulog,
            nullptr,
            [&](const DataBinding& binding, Series& s, FigureId, uint32_t)
            { return read_log_field(logs, binding, axes, s); });
        return resolver.resolve(uri, series, 0, 0);
    };
}

// What an add-on draws for a log goes to the curves that are of it now, in every figure.
void settle(LogBrowserPanel& logs)
{
    for (Figure* figure : logs.figures())
        logs.update_figure(*figure);
}

uint32_t id_of(const LogBrowserPanel& logs, const std::string& source)
{
    const auto file = std::ranges::find(logs.files(), source, &LogBrowserPanel::OpenFile::source);
    return file == logs.files().end() ? 0 : file->id;
}

// Which logs are open, as the part of an undo step that is undone first.  0: none.
UndoAction files_step(LogBrowserPanel& logs, uint32_t opened, uint32_t closed)
{
    const auto swap = [&logs](uint32_t close, uint32_t reopen)
    {
        settle(logs);
        if (LogFileView* view = close != 0 ? logs.file_view(close) : nullptr)
            for (Figure* figure : logs.figures())
                view->before_undo(*figure);
        if (reopen != 0)
            logs.reopen_file(reopen);
        if (close != 0)
            logs.close_file(close);
    };
    UndoAction step;
    step.description = "Replace file";
    step.owner       = &UI_STATE_OWNER;
    step.undo_fn     = [swap, opened, closed] { swap(opened, closed); };
    step.redo_fn     = [swap, opened, closed] { swap(closed, opened); };
    return step;
}

}   // namespace

BindingResult read_log_field(const LogBrowserPanel& logs,
                             const DataBinding&     binding,
                             Axes&                  axes,
                             Series&                series)
{
    BindingResult result;
    result.message   = logs.fill_series(binding, axes, series);
    const auto* file = logs.file_with(binding);
    if (!result.message.empty() || !file)
    {
        result.no_field = !file && !binding.file.empty() && logs.file_named(binding.file);
        return result;
    }
    result.status  = BindingStatus::Bound;
    result.message = "read from " + file->path;
    result.file    = file->source;
    return result;
}

LogReplacement replace_log(UndoManager*                 undo,
                           LogBrowserPanel&             logs,
                           UlogBindingProvider*         ulog,
                           const std::string&           from,
                           const std::string&           to,
                           bool                         was_open,
                           const std::function<void()>& also)
{
    LogReplacement done;
    const uint32_t old_id = from.empty() ? 0 : id_of(logs, from);
    const uint32_t new_id = id_of(logs, to);
    if (new_id == 0 || new_id == old_id)
        return done;
    LogFileView* const old_view = logs.file_view(old_id);
    settle(logs);
    if (LogFileView* view = logs.file_view(new_id); view && old_view && !was_open)
        view->take_place_of(*old_view);

    const std::vector<Figure*> figures = logs.figures();
    if (undo)
        undo->begin_group("Replace " + (from.empty() ? "the log" : std::string(csv_file_name(from)))
                          + " with " + std::string(csv_file_name(to)));
    done.curves = replace_log_curves(undo, figures, from, to, field_reader(logs, ulog));
    if (done.curves.series > 0 || done.curves.kept == 0)
    {
        settle(logs);
        if (also && done.curves.series > 0)
            also();
        done.computed =
            old_view
            && std::ranges::any_of(figures,
                                   [&](const Figure* f) { return old_view->shows_computed(*f); });
        done.closed = old_id != 0 && !done.computed && count_csv_series(figures, from) == 0;
        if (undo)
            undo->push(files_step(logs, was_open ? 0 : new_id, done.closed ? old_id : 0));
        if (done.closed)
            logs.close_file(old_id);
    }
    if (undo)
        undo->end_group();
    return done;
}

std::vector<SameField> fields_to_add(const LogBrowserPanel&     logs,
                                     const UlogBindingProvider* ulog,
                                     const Figure&              figure,
                                     uint32_t                   file_id)
{
    std::vector<SameField> out;
    const auto*            file = logs.find_file(file_id);
    if (!file)
        return out;
    for (Axes* axes : axes_with_twins(figure))
    {
        std::vector<DataBinding> drawn;
        for (const auto& s : axes->series())
            if (auto b = s ? parse_data_binding(s->data_binding()) : std::nullopt;
                b && is_log(*b) && b->file == file->source)
                drawn.push_back(std::move(*b));
        for (const auto& s : axes->series())
        {
            auto b = s ? parse_data_binding(s->data_binding()) : std::nullopt;
            if (!b || !is_log(*b) || b->file.empty() || b->file == file->source
                || !(dynamic_cast<LineSeries*>(s.get()) || dynamic_cast<StateSeries*>(s.get())))
                continue;
            b->file = file->source;
            // An add-on may have fields that it computes.
            const bool maybe = ulog && b->scheme == BindingScheme::Ulog
                               && open_file_extension(file->path) == "ulg";
            if (std::ranges::find(drawn, *b) != drawn.end() || (!maybe && !logs.file_with(*b)))
                continue;
            out.push_back({axes, s.get(), format_data_binding(*b)});
            drawn.push_back(std::move(*b));
        }
    }
    return out;
}

size_t add_log_to_plots(LogBrowserPanel&     logs,
                        UlogBindingProvider* ulog,
                        Figure&              figure,
                        uint32_t             file_id)
{
    const auto add = fields_to_add(logs, ulog, figure, file_id);
    if (add.empty())
        return 0;
    const std::string source = logs.find_file(file_id)->source;
    const std::string name   = logs.find_file(file_id)->name;
    // One curve of a log in each plot: a colour of its own that none of them has.
    // Several: the colours of the first log, in a line style of its own.
    std::set<std::string> others;
    std::set<int>         used;
    bool                  several = false;
    for (const Axes* axes : axes_with_twins(figure))
    {
        std::map<std::string, int> curves;
        for (const auto& s : axes->series())
        {
            const auto b = s ? parse_data_binding(s->data_binding()) : std::nullopt;
            if (!b || !is_log(*b) || b->file.empty() || b->file == source)
                continue;
            others.insert(b->file);
            several |= dynamic_cast<const LineSeries*>(s.get()) && ++curves[b->file] > 1;
        }
    }
    for (const SameField& f : add)
        for (const auto& s : f.axes->series())
            if (s)
                used.insert(s->auto_color_index());
    int color = 0;
    while (used.contains(color))
        ++color;
    constexpr std::array STYLES{LineStyle::Dashed,
                                LineStyle::Dotted,
                                LineStyle::DashDot,
                                LineStyle::DashDotDot};
    const LineStyle      style = STYLES[std::clamp<size_t>(others.size(), 1, STYLES.size()) - 1];

    size_t     added = 0;
    const auto read  = field_reader(logs, ulog);
    logs.edit(&figure,
              nullptr,
              "Add " + name + " to the plots",
              [&]
              {
                  for (const SameField& f : add)
                  {
                      const bool  fitted = !view_differs_from_fit(*f.axes);
                      const auto* like   = dynamic_cast<const LineSeries*>(f.of);
                      LineSeries* line   = like ? &f.axes->line() : nullptr;
                      Series&     made   = line ? static_cast<Series&>(*line) : f.axes->states();
                      made.set_data_binding(f.binding);
                      if (read(f.binding, made, *f.axes).status != BindingStatus::Bound)
                      {
                          f.axes->remove_series(f.axes->series().size() - 1);
                          continue;
                      }
                      ++added;
                      take_shift_of_file(logs.figures(), *f.axes, made);
                      if (line)
                          line->width(like->width()).draw_style(like->draw_style());
                      // States have colours of their own, the same in both strips.
                      if (line && !several)
                          line->set_auto_color_index(color);
                      else if (line)
                      {
                          line->line_style(style);
                          if (like->has_auto_color())
                              line->set_auto_color_index(like->auto_color_index());
                          else
                              line->color(like->color());
                      }
                      const auto               of   = parse_data_binding(f.of->data_binding());
                      const std::string        from = of ? of->file : std::string();
                      const std::string        base = label_without_file(f.of->label(), from);
                      std::vector<std::string> sources;
                      for (const auto& s : f.axes->series())
                          if (const auto b = parse_data_binding(s->data_binding()); b && is_log(*b))
                              sources.push_back(b->file);
                      f.of->label(file_label(base, from, sources));
                      made.label(file_label(base, source, sources));
                      if (fitted)
                          f.axes->auto_fit();
                  }
              });
    return added;
}

std::vector<LogFieldOf> field_of_all(const LogBrowserPanel& logs, uint32_t file_id, size_t field)
{
    std::vector<LogFieldOf> out;
    const auto*             file = logs.find_file(file_id);
    if (!file || !file->reader || field >= file->reader->fields().size())
        return out;
    const auto& wanted = file->reader->fields()[field];
    for (const auto& f : logs.files())
        if (const auto i =
                f.reader ? f.reader->find_field(wanted.topic, wanted.path) : std::nullopt)
            out.push_back({f.id, *i});
    return out;
}

}   // namespace spectra::ui::logs
