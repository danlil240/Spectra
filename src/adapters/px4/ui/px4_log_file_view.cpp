// px4_log_file_view.cpp — the PX4 add-on's ULog view in the Log Browser.

#include "adapters/px4/ui/px4_log_file_view.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <filesystem>
#include <utility>

#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/ulog_file_panel.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "ui/logs/log_browser_panel.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::px4
{

Px4LogFileView::Px4LogFileView(ui::logs::LogBrowserPanel& panel,
                               const logs::ULogLogReader& reader,
                               uint32_t                   file_id,
                               std::string                name,
                               std::string                presets_dir)
    : browser_(panel), view_(reader), file_id_(file_id), name_(std::move(name)),
      presets_dir_(std::move(presets_dir))
{
    ULogFilePanel& ulog = view_.panel();
    ulog.set_drag_source_id(file_id_);
    ulog.set_primary_name(name_);
    // One search box: the browser's own filters the log's topic tree too.
    ulog.set_external_filter(browser_.filter());
    ulog.set_field_callback(
        [this](const std::string& topic,
               const std::string& field,
               int                array_idx,
               uint8_t            multi_id,
               uint8_t            log_id,
               bool /*new_subplot*/)
        {
            if (log_id != 0)   // no comparison log here
                return;
            const std::string path =
                array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
            plot_field(topic, path, multi_id);
        });
    ulog.set_seek_callback(
        [this](double t)
        {
            if (draw_figure_)
                center_on(*draw_figure_, t);
        });
}

Px4LogFileView::~Px4LogFileView() = default;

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
    std::string error;
    LineSeries* line = view_.plot_field(*ax, topic, path, multi_id, error);
    if (!line)
    {
        browser_.set_status(error, true);
        return nullptr;
    }
    browser_.set_status(
        "Plotted " + line->label() + " (" + std::to_string(line->y_data().size()) + " samples)",
        false);
    return line;
}

size_t Px4LogFileView::plot_payload(const Px4FieldDragPayload& payload, Axes* target)
{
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

    // One axes for all of them: a drop on the welcome screen creates one figure.
    Axes* ax = browser_.axes_for(target);
    if (!ax)
    {
        browser_.set_status("No plot to add " + topic + " to", true);
        return 0;
    }
    size_t added = 0;
    for (const auto& p : paths)
        if (plot_field(topic, p, payload.multi_id, ax))
            ++added;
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

bool Px4LogFileView::apply_preset(const std::string& name)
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

    // Nothing to draw: say so without leaving an empty figure behind.
    const Px4LogFields& log = view_.fields();
    {
        std::vector<SubplotGroup> probe = s.groups;
        resolve_preset_fields(
            probe,
            [&log](const std::string& topic, uint8_t multi_id, const std::string& path)
            { return log.has_field(topic, multi_id, path); },
            /*drop_missing=*/true,
            {},
            [&log](const std::string& topic) { return log.best_instance(topic); });
        if (probe.empty())
        {
            browser_.set_status(name_ + " has none of the fields of preset " + name, true);
            return false;
        }
    }

    Figure* figure = browser_.new_figure(name + " - " + name_);
    if (!figure)
    {
        browser_.set_status("No figure to draw preset " + name + " in", true);
        return false;
    }
    const Px4PresetPlot out = view_.plot_preset(*figure, std::move(s.groups));
    std::string         msg = name + ": " + std::to_string(out.groups) + " plots";
    if (out.missing > 0)
        msg += ", " + std::to_string(out.missing) + " fields not in this log";
    if (!out.warnings.empty())
        msg += ". " + out.warnings.front();
    browser_.set_status(std::move(msg), false);
    return true;
}

bool Px4LogFileView::export_csv(const Figure& figure, const std::string& path)
{
    std::string       error;
    Px4CsvExportStats stats;
    if (!view_.export_csv(figure, path, error, &stats))
    {
        browser_.set_status("CSV export failed: " + error, true);
        return false;
    }
    browser_.set_status("Wrote " + std::to_string(stats.rows) + " rows of "
                            + std::to_string(stats.columns) + " fields to "
                            + std::filesystem::path(path).filename().string(),
                        false);
    return true;
}

bool Px4LogFileView::center_on(Figure& figure, double t)
{
    if (!view_.center_on(figure, t))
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
    view_.adopt(ax, line, std::move(topic), field.path, multi_id);
}

#ifndef SPECTRA_USE_IMGUI

void Px4LogFileView::draw(Figure*) {}

#else

void Px4LogFileView::draw(Figure* figure)
{
    // For the callbacks the ULog panel runs while it draws (seek to a message).
    draw_figure_ = figure;
    struct ClearFigure
    {
        Figure*& f;
        ~ClearFigure() { f = nullptr; }
    } clear_figure{draw_figure_};

    if (ImGui::Button("Preset..."))
    {
        preset_menu_ = preset_names();
        ImGui::OpenPopup("##px4_presets");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Draw a plot preset of this log in a new figure");
    if (ImGui::BeginPopup("##px4_presets"))
    {
        for (const auto& name : preset_menu_)
            if (ImGui::MenuItem(name.c_str()))
                apply_preset(name);
        ImGui::EndPopup();
    }

    ImGui::SameLine();
    bool modes = view_.show_modes();
    if (ImGui::Checkbox("Flight modes", &modes))
        view_.set_show_modes(modes);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Shade each flight mode on the plots of this log");
    ImGui::SameLine();
    bool events = view_.show_events();
    if (ImGui::Checkbox("Events", &events))
        view_.set_show_events(events);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Mark arming, failsafes, parameter changes and warnings");

    ImGui::SameLine();
    ImGui::BeginDisabled(figure == nullptr || !browser_.can_ask_save_path());
    if (ImGui::Button("Export CSV..."))
    {
        const std::string name = std::filesystem::path(name_).stem().string() + ".csv";
        const std::string path = browser_.ask_save_path(name);
        if (!path.empty())
            export_csv(*figure, path);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(
            "Write the fields of this log plotted in the current figure to a CSV file\n"
            "(time in seconds since boot, one row per logged timestamp)");

    // With one log the panel fills the window; with several each gets a fixed height.
    const float height =
        browser_.files().size() == 1 ? 0.0f : ImGui::GetTextLineHeightWithSpacing() * 24.0f;
    ImGui::BeginChild("##ulog_panel", ImVec2(0.0f, height), 0);
    view_.panel().draw_tabs();
    ImGui::EndChild();
}

#endif   // SPECTRA_USE_IMGUI

ui::logs::LogFileViewFactory make_ulog_file_view_factory(std::string presets_dir)
{
    if (presets_dir.empty())
        presets_dir = Px4Session::default_presets_dir();
    return
        [presets_dir](ui::logs::LogBrowserPanel&   panel,
                      const ui::logs::LogFileInfo& file) -> std::unique_ptr<ui::logs::LogFileView>
    {
        const auto* ulog = dynamic_cast<const logs::ULogLogReader*>(file.reader);
        if (!ulog)
            return nullptr;
        return std::make_unique<Px4LogFileView>(panel, *ulog, file.id, file.name, presets_dir);
    };
}

Px4LogFileView* find_px4_file_view(const ui::logs::LogBrowserPanel& panel, uint32_t file_id)
{
    return dynamic_cast<Px4LogFileView*>(panel.file_view(file_id));
}

}   // namespace spectra::px4
