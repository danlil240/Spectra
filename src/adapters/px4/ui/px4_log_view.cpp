#include "adapters/px4/ui/px4_log_view.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#include "adapters/px4/logs/px4_instances.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "adapters/px4/ui/ulog_file_panel.hpp"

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

bool holds_any(const Axes& ax, std::span<Series* const> series)
{
    return std::any_of(series.begin(),
                       series.end(),
                       [&ax](const Series* s) { return axes_hold(ax, s); });
}

}   // namespace

Px4LogView::Px4LogView(const logs::ULogLogReader& index)
    : index_(index), fields_(index), timeline_(build_px4_timeline(index.ulog()))
{
}

Px4LogView::~Px4LogView() = default;

// ─── Plotting ────────────────────────────────────────────────────────────

LineSeries* Px4LogView::plot_field(Axes&              ax,
                                   const std::string& topic,
                                   const std::string& path,
                                   uint8_t            multi_id,
                                   std::string&       error)
{
    const bool  first = ax.series().empty();
    LineSeries* line  = plot_px4_field(ax, fields_, topic, path, multi_id, error);
    if (!line)
        return nullptr;
    plotted_[line] = {topic, path, multi_id};
    if (first && ax.xlabel().empty())
        ax.xlabel("Time (s)");
    decorate(ax);
    ax.auto_fit();
    return line;
}

Px4PresetPlot Px4LogView::plot_preset(Figure& figure, std::vector<SubplotGroup> groups)
{
    Px4PresetPlot out = plot_px4_preset(figure, std::move(groups), fields_);
    for (const auto& f : out.fields)
        plotted_[f.series] = {f.topic, f.path, f.multi_id};
    for (Axes* ax : out.time_axes)
        decorate(*ax);
    return out;
}

void Px4LogView::adopt(Axes&         ax,
                       const Series& s,
                       std::string   topic,
                       std::string   path,
                       uint8_t       multi_id)
{
    plotted_[&s] = {std::move(topic), std::move(path), multi_id};
    decorate(ax);
}

const Px4LogView::PlottedField* Px4LogView::plotted_field(const Series* s) const
{
    const auto it = plotted_.find(s);
    return it == plotted_.end() ? nullptr : &it->second;
}

// ─── Flight modes and events ─────────────────────────────────────────────

void Px4LogView::redecorate(Axes& ax, AxesDecor& d)
{
    remove_series_from(ax, d.series);
    d.series = add_timeline(ax, timeline_, show_modes_, show_events_);
    d.modes  = show_modes_;
    d.events = show_events_;
}

void Px4LogView::decorate(Axes& ax)
{
    AxesDecor& d = decor_[&ax];
    // Already there (a second field on the same axes): leave it.
    if (!d.series.empty() && holds_any(ax, d.series) && d.modes == show_modes_
        && d.events == show_events_)
        return;
    redecorate(ax, d);
}

bool Px4LogView::decorates(const Axes& ax) const
{
    return decor_.count(&ax) != 0;
}

void Px4LogView::update(Figure& figure)
{
    for_each_axes(figure,
                  [this](Axes& ax)
                  {
                      const auto it = decor_.find(&ax);
                      if (it == decor_.end())
                          return;
                      AxesDecor& d = it->second;
                      // Its decorations were removed with the rest of the plot,
                      // or this is a new axes where a closed one used to be.
                      if (!d.series.empty() && !holds_any(ax, d.series))
                      {
                          decor_.erase(it);
                          return;
                      }
                      // Forget decorations removed by hand, so a series that
                      // later reuses their address is never taken for one.
                      std::erase_if(d.series, [&ax](const Series* s) { return !axes_hold(ax, s); });
                      if (d.modes != show_modes_ || d.events != show_events_)
                          redecorate(ax, d);
                      refit_mode_bands(ax, d.series);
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

bool Px4LogView::center_on(Figure& figure, double t) const
{
    const std::vector<Axes*> axes = time_axes(figure);
    if (axes.empty())
        return false;
    center_axes_on(axes, t);
    return true;
}

// ─── CSV ─────────────────────────────────────────────────────────────────

std::vector<std::string> Px4LogView::csv_columns(const Figure& figure) const
{
    std::vector<std::string>        columns;
    std::unordered_set<std::string> seen;
    auto                            visit = [&](const Axes& ax)
    {
        for (const auto& s : ax.series())
            if (const PlottedField* f = plotted_field(s.get()))
            {
                std::string col = px4_default_field_label(f->topic, f->path, f->multi_id);
                if (seen.insert(col).second)
                    columns.push_back(std::move(col));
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

bool Px4LogView::export_csv(const Figure&      figure,
                            const std::string& path,
                            std::string&       error,
                            Px4CsvExportStats* stats) const
{
    Px4CsvExportOptions opts;
    opts.columns   = csv_columns(figure);
    opts.boot_time = true;   // the plots' time axis
    if (opts.columns.empty())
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
    const bool        ok = px4_export_csv(index_, opts, 0.0, out, s, error);
    out.close();
    if (!ok)
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return false;
    }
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

}   // namespace spectra::px4
