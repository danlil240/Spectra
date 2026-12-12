// log_browser_panel.cpp — log file browser panel implementation.

#include "log_browser_panel.hpp"

#include "ui/data/csv_plot.hpp"
#include "ui/data/time_axis.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <filesystem>
#include <span>
#include <utility>

#include "io/logs/px4/px4_presets.hpp"
#include "io/logs/px4/px4_session.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "ui/logs/px4/ulog_file_panel.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::ui::logs
{

namespace sl  = spectra::logs;
namespace px4 = spectra::px4;

LogBrowserPanel::LogBrowserPanel() : px4_presets_dir_(px4::Px4Session::default_presets_dir()) {}
LogBrowserPanel::~LogBrowserPanel() = default;

void LogBrowserPanel::set_registry(const sl::LogReaderRegistry* r)
{
    registry_ = r;
}

const sl::LogReaderRegistry& LogBrowserPanel::registry() const
{
    if (registry_)
        return *registry_;
    if (!own_registry_)
    {
        // Lazily built so panels wired to an app registry never pay for it.
        own_registry_ = std::make_unique<sl::LogReaderRegistry>();
        sl::register_builtin_log_readers(*own_registry_);
    }
    return *own_registry_;
}

void LogBrowserPanel::set_status(std::string msg, bool error)
{
    status_       = std::move(msg);
    status_error_ = error;
}

bool LogBrowserPanel::can_open(const std::string& path) const
{
    return registry().can_open(path);
}

bool LogBrowserPanel::open_file(const std::string& path)
{
    visible_ = true;

    std::string error;
    auto        reader = registry().open(path, &error);
    if (!reader)
    {
        set_status(error, true);
        return false;
    }

    // Re-opening a file replaces its entry (fresh contents, new id so stale
    // drag payloads cannot address the new field list).
    files_.erase(std::remove_if(files_.begin(),
                                files_.end(),
                                [&](const OpenFile& f) { return f.path == path; }),
                 files_.end());

    OpenFile f;
    f.id     = next_file_id_++;
    f.path   = path;
    f.name   = std::filesystem::path(path).filename().string();
    f.tree   = sl::build_field_tree(reader->fields());
    f.reader = std::move(reader);

    std::string msg = "Opened " + f.name + " (" + std::string(f.reader->format_name()) + ", "
                      + std::to_string(f.reader->fields().size()) + " fields)";
    const bool has_warnings = !f.reader->warnings().empty();
    if (has_warnings)
        msg += ". " + f.reader->warnings().front();
    set_status(std::move(msg), false);

    if (const auto* ulog = dynamic_cast<const sl::ULogLogReader*>(f.reader.get()))
        f.px4 = std::make_unique<px4::Px4LogView>(*ulog);

    files_.push_back(std::move(f));
    if (files_.back().px4)
        wire_px4_panel(files_.back());
    return true;
}

void LogBrowserPanel::wire_px4_panel(OpenFile& file)
{
    px4::ULogFilePanel& panel = file.px4->panel();
    const uint32_t      id    = file.id;
    panel.set_drag_source_id(id);
    panel.set_primary_name(file.name);
    // One search box: the browser's own filters the log's topic tree too.
    panel.set_external_filter(filter_buf_);
    panel.set_field_callback(
        [this, id](const std::string& topic,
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
            plot_px4_field(id, topic, path, multi_id);
        });
    panel.set_seek_callback(
        [this, id](double t)
        {
            if (draw_figure_)
                center_px4_plots(id, *draw_figure_, t);
        });
}

void LogBrowserPanel::close_file(uint32_t file_id)
{
    files_.erase(std::remove_if(files_.begin(),
                                files_.end(),
                                [&](const OpenFile& f) { return f.id == file_id; }),
                 files_.end());
}

const LogBrowserPanel::OpenFile* LogBrowserPanel::find_file(uint32_t file_id) const
{
    for (const auto& f : files_)
    {
        if (f.id == file_id)
            return &f;
    }
    return nullptr;
}

LogBrowserPanel::OpenFile* LogBrowserPanel::find_file(uint32_t file_id)
{
    return const_cast<OpenFile*>(std::as_const(*this).find_file(file_id));
}

LineSeries* LogBrowserPanel::plot_field(uint32_t file_id, size_t field_index, Axes* target)
{
    OpenFile* file = find_file(file_id);
    if (!file || !file->reader)
    {
        set_status("That log file is no longer open", true);
        return nullptr;
    }
    const auto& fields = file->reader->fields();
    if (field_index >= fields.size())
    {
        set_status("Unknown field", true);
        return nullptr;
    }
    const sl::LogField& field = fields[field_index];

    sl::LogSeries data;
    if (!file->reader->read(field_index, data))
    {
        set_status(field.full_name() + ": " + file->reader->last_error(), true);
        return nullptr;
    }
    if (data.time.empty())
    {
        set_status(field.full_name() + " has no samples", true);
        return nullptr;
    }

    Axes* ax = target ? target : (axes_provider_ ? axes_provider_() : nullptr);
    if (!ax)
    {
        set_status("No plot to add " + field.full_name() + " to", true);
        return nullptr;
    }

    const bool first_series = ax->series().empty();
    // A view the user zoomed or panned stays (QA S1-04).
    const bool keep_view = !first_series && view_differs_from_fit(*ax);
    auto&      line      = ax->line();
    // Log time reads as seconds from the start of the recording (an MCAP log
    // time is a Unix timestamp); "X axis as date/time" switches to dates.
    const double time_shift = log_time_shift(*ax, data.time.front());
    line.set_x(std::span<const double>(data.time));
    line.set_y(std::span<const float>(data.values));
    line.x_offset(line.x_offset() - time_shift);
    line.label(field.full_name());
    if (first_series && ax->xlabel().empty())
        ax->xlabel("Time (s)");
    if (file->px4)
    {
        // A ULog field (e.g. from the data sidebar): the log's flight modes and
        // events go on the axes, and the field counts for CSV export.
        auto [topic, multi_id] = px4::Px4LogFields::split_topic_key(field.topic);
        file->px4->adopt(*ax, line, std::move(topic), field.path, multi_id);
    }
    if (!keep_view)
        ax->auto_fit();

    set_status(
        "Plotted " + field.full_name() + " (" + std::to_string(data.time.size()) + " samples)",
        false);
    return &line;
}

// ─── PX4 ULog ────────────────────────────────────────────────────────────────

LineSeries* LogBrowserPanel::plot_px4_field(uint32_t           file_id,
                                            const std::string& topic,
                                            const std::string& path,
                                            uint8_t            multi_id,
                                            Axes*              target)
{
    OpenFile* file = find_file(file_id);
    if (!file || !file->px4)
    {
        set_status("That log file is no longer open", true);
        return nullptr;
    }
    Axes* ax = target ? target : (axes_provider_ ? axes_provider_() : nullptr);
    if (!ax)
    {
        set_status("No plot to add " + topic + "." + path + " to", true);
        return nullptr;
    }
    std::string error;
    LineSeries* line = file->px4->plot_field(*ax, topic, path, multi_id, error);
    if (!line)
    {
        set_status(error, true);
        return nullptr;
    }
    set_status(
        "Plotted " + line->label() + " (" + std::to_string(line->y_data().size()) + " samples)",
        false);
    return line;
}

size_t LogBrowserPanel::plot_px4_payload(const px4::Px4FieldDragPayload& payload, Axes* target)
{
    // The payload buffers are always NUL-terminated.
    const std::string topic(payload.topic);
    const std::string field(payload.field);
    if (payload.live || topic.empty())
        return 0;
    OpenFile* file = find_file(payload.source_id);
    if (!file || !file->px4)
    {
        set_status("That log file is no longer open", true);
        return 0;
    }

    std::vector<std::string> paths;
    if (!field.empty())
        paths.push_back(
            payload.array_idx >= 0 ? field + "[" + std::to_string(payload.array_idx) + "]" : field);
    else
        paths = file->px4->fields().topic_fields(topic, payload.multi_id);
    if (paths.empty())
    {
        set_status("Topic " + topic + " has no fields to plot", true);
        return 0;
    }

    // One axes for all of them: a drop on the welcome screen creates one figure.
    Axes* ax = target ? target : (axes_provider_ ? axes_provider_() : nullptr);
    if (!ax)
    {
        set_status("No plot to add " + topic + " to", true);
        return 0;
    }
    size_t added = 0;
    for (const auto& p : paths)
        if (plot_px4_field(payload.source_id, topic, p, payload.multi_id, ax))
            ++added;
    if (added > 1)
        set_status("Plotted " + std::to_string(added) + " fields of " + topic, false);
    return added;
}

std::vector<std::string> LogBrowserPanel::px4_preset_names() const
{
    std::vector<std::string> names;
    for (const auto& p : px4::builtin_presets())
        names.push_back(p.name);
    for (auto& n : px4::list_preset_files(px4_presets_dir_))
        if (std::find(names.begin(), names.end(), n) == names.end())
            names.push_back(std::move(n));
    return names;
}

bool LogBrowserPanel::apply_px4_preset(uint32_t file_id, const std::string& name)
{
    OpenFile* file = find_file(file_id);
    if (!file || !file->px4)
    {
        set_status("That log file is no longer open", true);
        return false;
    }

    // A preset saved under a built-in name (from spectra-px4) replaces it.
    px4::Px4Session s;
    std::string     error;
    std::error_code ec;
    const auto      saved  = std::filesystem::path(px4_presets_dir_) / (name + ".json");
    bool            loaded = false;
    if (!px4_presets_dir_.empty() && std::filesystem::is_regular_file(saved, ec))
        loaded = s.load(saved.string(), error);
    else if (const px4::BuiltinPreset* b = px4::find_builtin_preset(name))
        loaded = s.from_json_text(b->json, error);
    else
        error = "no such preset";
    if (!loaded)
    {
        set_status("Could not load preset " + name + ": " + error, true);
        return false;
    }

    // Nothing to draw: say so without leaving an empty figure behind.
    const px4::Px4LogFields& log = file->px4->fields();
    {
        std::vector<px4::SubplotGroup> probe = s.groups;
        px4::resolve_preset_fields(
            probe,
            [&log](const std::string& topic, uint8_t multi_id, const std::string& path)
            { return log.has_field(topic, multi_id, path); },
            /*drop_missing=*/true,
            {},
            [&log](const std::string& topic) { return log.best_instance(topic); });
        if (probe.empty())
        {
            set_status(file->name + " has none of the fields of preset " + name, true);
            return false;
        }
    }

    Figure* figure = figure_factory_ ? figure_factory_(name + " - " + file->name) : nullptr;
    if (!figure)
    {
        set_status("No figure to draw preset " + name + " in", true);
        return false;
    }
    const px4::Px4PresetPlot out = file->px4->plot_preset(*figure, std::move(s.groups));
    std::string              msg = name + ": " + std::to_string(out.groups) + " plots";
    if (out.missing > 0)
        msg += ", " + std::to_string(out.missing) + " fields not in this log";
    if (!out.warnings.empty())
        msg += ". " + out.warnings.front();
    set_status(std::move(msg), false);
    return true;
}

bool LogBrowserPanel::export_px4_csv(uint32_t           file_id,
                                     const Figure&      figure,
                                     const std::string& path)
{
    const OpenFile* file = find_file(file_id);
    if (!file || !file->px4)
    {
        set_status("That log file is no longer open", true);
        return false;
    }
    std::string            error;
    px4::Px4CsvExportStats stats;
    if (!file->px4->export_csv(figure, path, error, &stats))
    {
        set_status("CSV export failed: " + error, true);
        return false;
    }
    set_status("Wrote " + std::to_string(stats.rows) + " rows of " + std::to_string(stats.columns)
                   + " fields to " + std::filesystem::path(path).filename().string(),
               false);
    return true;
}

bool LogBrowserPanel::center_px4_plots(uint32_t file_id, Figure& figure, double t)
{
    const OpenFile* file = find_file(file_id);
    if (!file || !file->px4)
        return false;
    if (!file->px4->center_on(figure, t))
    {
        set_status("No plot of " + file->name + " in the current figure", true);
        return false;
    }
    return true;
}

void LogBrowserPanel::update_figure(Figure& figure)
{
    for (auto& f : files_)
        if (f.px4)
            f.px4->update(figure);
}

// ─── UI ──────────────────────────────────────────────────────────────────────

void LogBrowserPanel::set_filter(const std::string& text)
{
    const size_t n = std::min(text.size(), sizeof(filter_buf_) - 1);
    std::copy_n(text.begin(), n, filter_buf_);
    filter_buf_[n] = '\0';
}

bool LogBrowserPanel::subtree_matches(const OpenFile& file, const sl::LogFieldNode& node) const
{
    if (node.field_index >= 0)
    {
        const auto& fields = file.reader->fields();
        return sl::field_matches_filter(fields[static_cast<size_t>(node.field_index)], filter_buf_);
    }
    return std::any_of(node.children.begin(),
                       node.children.end(),
                       [&](const sl::LogFieldNode& c) { return subtree_matches(file, c); });
}

#ifndef SPECTRA_USE_IMGUI

void LogBrowserPanel::draw(Figure*) {}
void LogBrowserPanel::draw_file(OpenFile&, bool) {}
void LogBrowserPanel::draw_px4_file(OpenFile&) {}
bool LogBrowserPanel::draw_node(const OpenFile&, const sl::LogFieldNode&, bool)
{
    return false;
}

#else

void LogBrowserPanel::draw(Figure* figure)
{
    if (!visible_)
        return;
    // For the callbacks the ULog panels run while they draw (seek to a message).
    draw_figure_ = figure;
    struct ClearFigure
    {
        Figure*& f;
        ~ClearFigure() { f = nullptr; }
    } clear_figure{draw_figure_};

    // Room for the ULog tabs (Topics .. Log) and a tree of ~20 rows, at the
    // left of the window, clear of most of the plot.
    {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float          h  = std::min(720.0f, vp->WorkSize.y * 0.8f);
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 80.0f, vp->WorkPos.y + 60.0f),
                                ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(520.0f, h), ImGuiCond_FirstUseEver);
    }
    if (!ImGui::Begin("Log Browser", &visible_))
    {
        ImGui::End();
        return;
    }

    if (ImGui::Button("Open..."))
    {
        if (open_dialog_cb_)
            open_dialog_cb_();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Open a log file (or drop one onto the window)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##log_filter", "Search fields...", filter_buf_, sizeof(filter_buf_));

    if (!status_.empty())
    {
        const auto& th = ui::theme();
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ui::to_imvec4(status_error_ ? th.error : th.text_secondary));
        ImGui::TextWrapped("%s", status_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    ImGui::BeginChild("##log_tree", ImVec2(0, 0), 0);
    if (files_.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().text_secondary));
        ImGui::TextWrapped(
            "Open a ULog (.ulg) or MCAP (.mcap) file with File > Open Log..., or drop one onto "
            "the window. Drag a field onto a plot, or double-click it, to plot it.");
        ImGui::PopStyleColor();
    }
    const bool filtering = filter_buf_[0] != '\0';
    for (auto& f : files_)
        draw_file(f, filtering);
    ImGui::EndChild();

    ImGui::End();

    if (pending_close_ != 0)
    {
        close_file(pending_close_);
        pending_close_ = 0;
    }
}

void LogBrowserPanel::draw_file(OpenFile& file, bool filtering)
{
    ImGui::PushID(static_cast<int>(file.id));
    const std::string header =
        file.name + "  [" + std::string(file.reader->format_name()) + "]###file";
    ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);
    const bool open = ImGui::CollapsingHeader(header.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", file.path.c_str());
    if (ImGui::BeginPopupContextItem("##file_ctx"))
    {
        if (ImGui::MenuItem("Close"))
            pending_close_ = file.id;
        ImGui::EndPopup();
    }

    if (open)
    {
        for (const auto& w : file.reader->warnings())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(ui::theme().warning));
            ImGui::TextWrapped("%s", w.c_str());
            ImGui::PopStyleColor();
        }

        if (file.px4)
        {
            draw_px4_file(file);
            ImGui::PopID();
            return;
        }

        bool any = false;
        for (const auto& topic : file.tree.children)
            any |= draw_node(file, topic, filtering);
        if (!any && filtering)
            ImGui::TextDisabled("No fields match \"%s\".", filter_buf_);
        else if (!any)
            ImGui::TextDisabled("No plottable fields.");
    }
    ImGui::PopID();
}

void LogBrowserPanel::draw_px4_file(OpenFile& file)
{
    px4::Px4LogView& view = *file.px4;

    if (ImGui::Button("Preset..."))
    {
        px4_preset_menu_ = px4_preset_names();
        ImGui::OpenPopup("##px4_presets");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Draw a plot preset of this log in a new figure");
    if (ImGui::BeginPopup("##px4_presets"))
    {
        for (const auto& name : px4_preset_menu_)
            if (ImGui::MenuItem(name.c_str()))
                apply_px4_preset(file.id, name);
        ImGui::EndPopup();
    }

    ImGui::SameLine();
    bool modes = view.show_modes();
    if (ImGui::Checkbox("Flight modes", &modes))
        view.set_show_modes(modes);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Shade each flight mode on the plots of this log");
    ImGui::SameLine();
    bool events = view.show_events();
    if (ImGui::Checkbox("Events", &events))
        view.set_show_events(events);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Mark arming, failsafes, parameter changes and warnings");

    ImGui::SameLine();
    ImGui::BeginDisabled(draw_figure_ == nullptr || !save_path_cb_);
    if (ImGui::Button("Export CSV..."))
    {
        const std::string name = std::filesystem::path(file.name).stem().string() + ".csv";
        const std::string path = save_path_cb_(name);
        if (!path.empty())
            export_px4_csv(file.id, *draw_figure_, path);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(
            "Write the fields of this log plotted in the current figure to a CSV file\n"
            "(time in seconds since boot, one row per logged timestamp)");

    // With one log the panel fills the window; with several each gets a fixed height.
    const float height = files_.size() == 1 ? 0.0f : ImGui::GetTextLineHeightWithSpacing() * 24.0f;
    ImGui::BeginChild("##ulog_panel", ImVec2(0.0f, height), 0);
    view.panel().draw_tabs();
    ImGui::EndChild();
}

bool LogBrowserPanel::draw_node(const OpenFile& file, const sl::LogFieldNode& node, bool filtering)
{
    if (filtering && !subtree_matches(file, node))
        return false;

    if (node.field_index >= 0)
    {
        const auto&         fields = file.reader->fields();
        const sl::LogField& field  = fields[static_cast<size_t>(node.field_index)];

        ImGui::PushID(node.field_index);
        ImGui::TreeNodeEx(node.name.c_str(),
                          ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen
                              | ImGuiTreeNodeFlags_SpanAvailWidth);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            plot_field(file.id, static_cast<size_t>(node.field_index));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        {
            ImGui::SetTooltip("%s\ntype: %s%s%s\nsamples: %zu\nDrag onto a plot or double-click",
                              field.full_name().c_str(),
                              field.type.empty() ? "?" : field.type.c_str(),
                              field.unit.empty() ? "" : "\nunit: ",
                              field.unit.c_str(),
                              field.sample_count);
        }
        if (ImGui::BeginDragDropSource())
        {
            LogFieldDragPayload payload;
            payload.file_id     = file.id;
            payload.field_index = static_cast<uint32_t>(node.field_index);
            ImGui::SetDragDropPayload(LOG_FIELD_DRAG_TYPE, &payload, sizeof(payload));
            ImGui::TextUnformatted(field.full_name().c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%zu", field.sample_count);
        ImGui::PopID();
        return true;
    }

    // Group: open while searching so matches are visible.
    if (filtering)
        ImGui::SetNextItemOpen(true);
    const bool open = ImGui::TreeNodeEx(node.name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
    if (open)
    {
        for (const auto& child : node.children)
            draw_node(file, child, filtering);
        ImGui::TreePop();
    }
    return true;
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::ui::logs
