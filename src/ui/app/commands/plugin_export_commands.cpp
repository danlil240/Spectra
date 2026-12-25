// plugin_export_commands.cpp — File commands for plugin export formats.

#include "plugin_export_commands.hpp"

#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <span>

#include "core/stored_samples.hpp"
#include "ui/accessibility/accessible_summary.hpp"
#include "ui/automation/automation_json.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/data/clipboard_export.hpp"
#include "ui/dialogs/file_dialog.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/theme/icons.hpp"

namespace spectra
{

namespace
{

constexpr std::string_view kCommandPrefix = "file.export_plugin.";

template <typename T>
void append_number(std::string& out, T value)
{
    if (!std::isfinite(value))
    {
        out += "null";
        return;
    }
    char buf[64];
    auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), value);
    if (ec != std::errc{})
    {
        out += "null";
        return;
    }
    out.append(buf, end);
}

// Writes "[v0,v1,...]" with each value = offset + data[i].  A zero offset keeps
// the float's own shortest representation (0.1 rather than 0.10000000149...).
void append_array(std::string& out, const data::SampleView& data, double offset)
{
    out += '[';
    data.for_each_run(0,
                      data.size(),
                      [&](auto run, size_t at)
                      {
                          for (const auto value : run)
                          {
                              if (at++ > 0)
                                  out += ',';
                              if (offset == 0.0)
                                  append_number(out, value);
                              else
                                  append_number(out, offset + static_cast<double>(value));
                          }
                      });
    out += ']';
}

void append_string(std::string& out, std::string_view key, const std::string& value)
{
    out += '"';
    out += key;
    out += "\":\"";
    out += json_escape(value);
    out += '"';
}

// The x and y samples of a 2D line or point series; empty for others.
data::SampleView samples_of(const Series& s, bool x)
{
    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        return x ? detail::StoredSamples::x(*chunked) : detail::StoredSamples::y(*chunked);
    return x ? detail::stored_x(s) : detail::stored_y(s);
}

void append_xy_series(std::string& out, const Series& s, const char* type)
{
    out += '{';
    append_string(out, "label", s.label());
    out += ",\"type\":\"";
    out += type;
    out += "\",\"x\":";
    append_array(out, samples_of(s, true), s.x_offset());
    out += ",\"y\":";
    append_array(out, samples_of(s, false), s.y_offset());
    out += '}';
}

}   // namespace

std::string plugin_export_command_id(std::string_view format_name)
{
    std::string id(kCommandPrefix);
    id += format_name;
    return id;
}

std::string figure_to_export_json(const Figure& figure, std::vector<std::string>* left_out)
{
    std::string out        = "{\"axes\":[";
    bool        first_axes = true;
    const auto  leave_out  = [left_out](const Series& s)
    {
        if (left_out)
            left_out->push_back(s.label().empty() ? series_kind_name(s) : s.label());
    };
    const auto add_axes = [&](const Axes& ax, size_t index)
    {
        if (!first_axes)
            out += ',';
        first_axes = false;

        // A right axis has the title and x axis of its subplot.
        const Axes& host = ax.is_twin() ? *ax.twin_host() : ax;
        out += "{\"index\":";
        out += std::to_string(index);
        out += ',';
        append_string(out, "title", host.title());
        out += ',';
        append_string(out, "xlabel", host.xlabel());
        out += ',';
        append_string(out, "ylabel", ax.ylabel());
        if (ax.is_twin())
            out += ",\"right_axis\":true";
        out += ",\"series\":[";

        bool first_series = true;
        for (const auto& s : ax.series())
        {
            if (!s)
                continue;
            const bool scatter = dynamic_cast<const ScatterSeries*>(s.get()) != nullptr;
            if (!scatter && !dynamic_cast<const LineSeries*>(s.get())
                && !dynamic_cast<const ChunkedLineSeries*>(s.get()))
            {
                leave_out(*s);   // no x/y data to export
                continue;
            }
            if (!first_series)
                out += ',';
            append_xy_series(out, *s, scatter ? "scatter" : "line");
            first_series = false;
        }
        out += "]}";
    };
    size_t index = 0;
    for (const auto& ax : figure.axes())
    {
        if (ax)
            add_axes(*ax, index);
        if (ax && ax->twin())
            add_axes(*ax->twin(), index);
        ++index;
    }
    out += "]}";
    for (const auto& ax : figure.all_axes())
        if (ax)
            for (const auto& s : ax->series())
                if (s)
                    leave_out(*s);
    return out;
}

PluginExportCommands::~PluginExportCommands()
{
    detach();
}

void PluginExportCommands::attach(Options options)
{
    detach();
    if (!options.formats || !options.commands || !options.active_figure)
        return;
    options_ = std::move(options);

    listener_id_ = options_.formats->add_change_listener(
        [this](const ExportFormatInfo& info, ExportFormatRegistry::ChangeKind kind)
        {
            if (kind == ExportFormatRegistry::ChangeKind::Registered)
                add_command(info);
            else
                remove_command(info.name);
        });

    for (const auto& format : options_.formats->available_formats())
        add_command(format);
}

void PluginExportCommands::detach()
{
    if (options_.formats && listener_id_ != 0)
        options_.formats->remove_change_listener(listener_id_);
    listener_id_ = 0;

    if (options_.commands)
    {
        for (const auto& id : registered_ids_)
            options_.commands->unregister_command(id);
    }
    registered_ids_.clear();
    options_ = Options{};
}

void PluginExportCommands::add_command(const ExportFormatInfo& format)
{
    const std::string id = plugin_export_command_id(format.name);

    Command cmd;
    cmd.id       = id;
    cmd.label    = "Export " + format.name + " (." + format.extension + ")";
    cmd.category = "File";
    cmd.icon     = static_cast<uint16_t>(ui::Icon::Export);
    cmd.callback = [options = options_, format]()
    {
        Figure* fig = *options.active_figure;
        if (!fig)
            return;

        const auto write = [options, format](const Figure& figure, const std::string& path)
        {
            const std::string name = std::filesystem::path(path).filename().string();
            if (options.is_plotted_file && options.is_plotted_file(path))
            {
                if (options.toasts)
                    options.toasts->error(
                        "Could not export " + name,
                        "This is the file you are plotting. Choose another name.");
                return;
            }
            std::vector<std::string> left_out;
            const std::string        json = figure_to_export_json(figure, &left_out);
            if (!options.formats->export_figure(format.name, json, nullptr, 0, 0, path))
            {
                SPECTRA_LOG_WARN("export", "Plugin export '{}' to '{}' failed", format.name, path);
                if (options.toasts)
                    options.toasts->error("Could not export " + name, "Cannot write " + path);
                return;
            }
            if (options.on_exported)
                options.on_exported(path);
            if (options.toasts)
                options.toasts->success(
                    "Exported " + name,
                    ui::ToastQueue::folder_detail(path)
                        + ui::ToastQueue::names_detail(". Left out: ", left_out));
        };
        if (options.ask_path)
        {
            if (const auto path = options.ask_path(format); path && !path->empty())
                write(*fig, *path);
            return;
        }
        std::string stem = options.default_stem ? options.default_stem() : std::string();
        if (stem.empty())
            stem = "spectra_export";
        ask_save_path_async(
            "Export " + format.name,
            format.extension == "csv" ? csv_export_name(*fig, stem) : stem + "." + format.extension,
            {"*." + format.extension},
            format.name,
            options.start_dir ? options.start_dir() : std::string(),
            [write, options, format, fig](const std::string& chosen)
            {
                std::string path = chosen;
                if (std::filesystem::path(path).extension().empty())
                    path += "." + format.extension;
                // Another figure may be active, or this one gone, by now.
                if (*options.active_figure != fig)
                {
                    SPECTRA_LOG_WARN("export",
                                     "'{}' not written: the figure is no longer "
                                     "the active one",
                                     path);
                    if (options.toasts)
                        options.toasts->error("Could not export " + format.name,
                                              "Another figure is active now");
                    return;
                }
                write(*fig, path);
            });
    };
    options_.commands->register_command(std::move(cmd));

    if (std::find(registered_ids_.begin(), registered_ids_.end(), id) == registered_ids_.end())
        registered_ids_.push_back(id);
}

void PluginExportCommands::remove_command(const std::string& format_name)
{
    const std::string id = plugin_export_command_id(format_name);
    auto              it = std::find(registered_ids_.begin(), registered_ids_.end(), id);
    if (it == registered_ids_.end())
        return;
    registered_ids_.erase(it);
    options_.commands->unregister_command(id);
}

}   // namespace spectra
