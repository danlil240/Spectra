#ifdef SPECTRA_USE_IMGUI

    #include "csv_export_dialog.hpp"

    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>

    #include <algorithm>
    #include <bit>
    #include <filesystem>
    #include <initializer_list>
    #include <limits>
    #include <string_view>
    #include <utility>
    #include "io/write_file.hpp"

    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra
{

void CsvExportDialog::open(const Figure& figure)
{
    open_          = true;
    first_frame_   = true;
    visible_only_  = figure_is_x_zoomed(figure);
    cursors_only_  = false;
    selected_only_ = false;
    pending_path_.clear();
}

CsvExportOptions CsvExportDialog::options() const
{
    CsvExportOptions o;
    o.visible_range_only = visible_only_;
    o.shared_x           = shared_x_;
    if (selected_only_ && host_.selected_series)
        o.only_series = host_.selected_series();
    const auto between = cursors_only_ && host_.cursor_range ? host_.cursor_range() : std::nullopt;
    if (!between)
        return o;
    o.visible_range_only = false;
    o.x_range_set        = true;
    o.x_min              = between->x.lo;
    o.x_max              = between->x.hi;
    // Only what is in the plots the cursors cross: the x of another one is no time.
    std::vector<const Series*> crossed;
    for (const Axes* host : between->axes)
        for (const Axes* side : std::initializer_list<const Axes*>{host, host->twin()})
            if (side)
                for (const auto& s : side->series())
                    if (s
                        && (o.only_series.empty()
                            || std::ranges::find(o.only_series, s.get()) != o.only_series.end()))
                        crossed.push_back(s.get());
    if (crossed.empty())
    {
        // None of the selected ones is there: no rows (an empty list would mean all).
        o.x_min = std::numeric_limits<double>::infinity();
        o.x_max = -o.x_min;
    }
    else
        o.only_series = std::move(crossed);
    return o;
}

bool CsvExportDialog::copy_table(const Figure&                           figure,
                                 const CsvExportOptions&                 options,
                                 ui::ToastQueue*                         toasts,
                                 const std::function<void(const char*)>& set_clipboard)
{
    SeriesTableStats  stats;
    const std::string tsv = figure_series_table(figure, options, '\t', &stats);
    if (tsv.empty() || stats.series == 0)
    {
        if (toasts)
            toasts->warning("Nothing to copy", "No 2D line or scatter series in this figure");
        return false;
    }
    if (stats.rows == 0)
    {
        if (toasts)
            toasts->warning("Nothing to copy",
                            options.x_range_set ? "No data points in the selected x-range"
                                                : "No data points in the visible x-range");
        return false;
    }
    if (tsv.size() > MAX_CLIPBOARD_BYTES)
    {
        if (toasts)
            toasts->warning("Too much data for the clipboard",
                            describe_table(stats) + " ("
                                + std::to_string(tsv.size() / (1024 * 1024))
                                + " MB). Zoom in and copy the visible range, or use "
                                  "File > Export > CSV Data.");
        return false;
    }
    if (set_clipboard)
        set_clipboard(tsv.c_str());
    // A large copy pastes into other X11 apps too: it is served with INCR
    // (platform/text_clipboard.hpp).
    if (toasts)
    {
        const char* detail = options.x_range_set          ? "Selected x-range, tab-separated"
                             : options.visible_range_only ? "Visible x-range, tab-separated"
                                                          : "All rows, tab-separated";
        toasts->success("Copied " + describe_table(stats), detail);
    }
    return true;
}

bool CsvExportDialog::export_to(const Figure&           figure,
                                const std::string&      path,
                                const CsvExportOptions& options,
                                const char*             what)
{
    const std::string name = std::filesystem::path(path).filename().string();
    if (host_.is_plotted_file && host_.is_plotted_file(path))
    {
        if (toasts_)
            toasts_->error("Could not export CSV",
                           name + " is the file you are plotting. Choose another name.");
        return false;
    }
    SeriesTableStats stats;
    std::string      error;
    const bool       ok = export_figure_csv(figure, path, options, &stats, &error);
    if (ok && host_.on_exported)
        host_.on_exported(path);
    if (ok && toasts_)
        toasts_->success("Exported " + name, describe_table(stats) + what);
    else if (toasts_)
        toasts_->error("Could not export CSV", error);
    return ok;
}

namespace
{
CsvExportOptions region_options(std::vector<const Axes*> axes, double x_min, double x_max)
{
    CsvExportOptions o;
    o.only_axes   = std::move(axes);
    o.x_range_set = true;
    o.x_min       = x_min;
    o.x_max       = x_max;
    return o;
}
}   // namespace

void CsvExportDialog::copy_region(const Figure&            figure,
                                  std::vector<const Axes*> axes,
                                  double                   x_min,
                                  double                   x_max)
{
    copy_table(figure,
               region_options(std::move(axes), x_min, x_max),
               toasts_,
               [](const char* text) { ImGui::SetClipboardText(text); });
}

void CsvExportDialog::ask_path(const std::string&                      title,
                               const std::string&                      suggested,
                               std::function<void(const std::string&)> chosen)
{
    ask_save_path_async(title,
                        suggested,
                        {"*.csv"},
                        "CSV file",
                        host_.start_dir ? host_.start_dir() : std::string(),
                        [chosen = std::move(chosen)](const std::string& picked)
                        {
                            std::string path = picked;
                            if (std::filesystem::path(path).extension().empty())
                                path += ".csv";
                            chosen(path);
                        });
}

std::string CsvExportDialog::stem_with(const std::string& name) const
{
    std::string stem = host_.default_stem ? host_.default_stem() : std::string();
    if (stem.empty())
        stem = "spectra_data";
    stem += '_';
    // Only what every file system takes.
    for (const char c : name)
        stem += std::string_view("/\\:*?\"<>| ").find(c) != std::string_view::npos
                        || static_cast<unsigned char>(c) < 32
                    ? '_'
                    : c;
    return stem;
}

void CsvExportDialog::export_region(const Figure&            figure,
                                    std::vector<const Axes*> axes,
                                    double                   x_min,
                                    double                   x_max,
                                    const std::string&       name)
{
    region_options_ = region_options(std::move(axes), x_min, x_max);
    ask_path("Export Selected Range as CSV",
             csv_export_name(figure, stem_with(name)),
             [this](const std::string& path) { region_path_ = path; });
}

void CsvExportDialog::export_list(const std::string& name, std::string csv)
{
    ask_path("Export List as CSV",
             stem_with(name) + ".csv",
             [this, csv = std::move(csv)](const std::string& path)
             {
                 const std::string file = std::filesystem::path(path).filename().string();
                 std::string       problem;
                 if (host_.is_plotted_file && host_.is_plotted_file(path))
                     problem = file + " is the file you are plotting. Choose another name.";
                 else if (!io::write_file(path, csv))
                     problem = io::write_error(path, csv.size());
                 else if (host_.on_exported)
                     host_.on_exported(path);
                 if (toasts_ && problem.empty())
                     toasts_->success("Exported " + file, ui::ToastQueue::folder_detail(path));
                 else if (toasts_)
                     toasts_->error("Could not export CSV", problem);
             });
}

const SeriesTableStats& CsvExportDialog::table_stats(const Figure& figure)
{
    // Finding the series that share their x reads every row.
    const CsvExportOptions o = options();
    std::vector<uint64_t>  key{o.visible_range_only, o.shared_x};
    if (o.x_range_set)
        key.insert(key.end(), {std::bit_cast<uint64_t>(o.x_min), std::bit_cast<uint64_t>(o.x_max)});
    for (const Series* s : o.only_series)
        key.push_back(s->instance_id());
    figure.for_each_axes(
        [&key](const AxesBase* ax)
        {
            for (const auto& s : ax->series())
                if (s)
                    key.insert(key.end(), {s->instance_id(), s->change_generation()});
        });
    for (const auto& ax : figure.axes())
        if (ax && o.visible_range_only)
            key.insert(key.end(),
                       {std::bit_cast<uint64_t>(ax->x_limits().min),
                        std::bit_cast<uint64_t>(ax->x_limits().max)});
    const double now = ImGui::GetTime();
    if (key != stats_key_
        && (now - stats_time_ > 0.5 || key.size() != stats_key_.size()
            || !std::equal(key.begin(), key.begin() + 2, stats_key_.begin())))
    {
        stats_      = figure_table_stats(figure, o);
        stats_key_  = std::move(key);
        stats_time_ = now;
    }
    return stats_;
}

void CsvExportDialog::draw(Figure* figure)
{
    if (!region_path_.empty())
    {
        const std::string path = std::move(region_path_);
        region_path_.clear();
        if (figure)
            export_to(*figure, path, region_options_, " (selected x-range)");
    }
    if (!open_)
    {
        pending_path_.clear();
        return;
    }
    if (!figure)
    {
        close();
        return;
    }
    if (!pending_path_.empty())
    {
        const std::string path = std::move(pending_path_);
        pending_path_.clear();
        const CsvExportOptions o    = options();
        const char*            what = o.x_range_set          ? " (between the cursors)"
                                      : o.visible_range_only ? " (visible x-range)"
                                                             : "";
        if (export_to(*figure, path, o, what))
        {
            close();
            return;
        }
    }

    const auto& c = ui::theme();
    if (first_frame_)
    {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f),
                                ImGuiCond_Always,
                                ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowFocus();
        first_frame_ = false;
    }
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::to_imvec4(c.bg_elevated));
    ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(c.border_default));
    const float ui_s = ui::overlay_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * ui_s, 14.0f * ui_s));
    bool keep_open = true;
    bool do_copy   = false;
    bool do_export = false;
    if (ImGui::Begin("Export CSV Data###spectra_csv_export",
                     &keep_open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize
                         | ImGuiWindowFlags_NoSavedSettings))
    {
        ui::use_keyboard_in_dialog();
        const size_t n_selected = host_.selected_series ? host_.selected_series().size() : 0;
        if (n_selected == 0)
            selected_only_ = false;

        const bool has_cursors = host_.cursor_range && host_.cursor_range().has_value();
        cursors_only_          = cursors_only_ && has_cursors;
        if (ui::widgets::checkbox_field("Visible x-range only", visible_only_) && visible_only_)
            cursors_only_ = false;
        ImGui::BeginDisabled(!has_cursors);
        if (ui::widgets::checkbox_field("Between cursors only", cursors_only_) && cursors_only_)
            visible_only_ = false;
        ImGui::EndDisabled();
        ui::widgets::checkbox_field("Shared x column", shared_x_);
        ImGui::BeginDisabled(n_selected == 0);
        ui::widgets::checkbox_field("Selected series only", selected_only_);
        ImGui::EndDisabled();

        const SeriesTableStats& stats = table_stats(*figure);
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary));
        ImGui::Text("%zu series in %zu columns%s",
                    stats.series,
                    stats.columns,
                    cursors_only_   ? ", rows between the cursors"
                    : visible_only_ ? ", rows inside the current x-range"
                                    : ", all rows");
        ImGui::PopStyleColor();
        ImGui::Spacing();

        const float button_w = 96.0f * ui_s;
        if (ImGui::Button("Cancel", ImVec2(button_w, 0.0f)))
            keep_open = false;
        ImGui::SameLine(0.0f, 8.0f * ui_s);
        if (ImGui::Button("Copy", ImVec2(button_w, 0.0f)))
            do_copy = true;
        ImGui::SameLine(0.0f, 8.0f * ui_s);
        ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(c.accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::to_imvec4(c.accent_hover));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_inverse));
        if (ImGui::Button("Export...", ImVec2(button_w, 0.0f))
            || (ImGui::IsWindowFocused() && ui::default_button_key_pressed()))
            do_export = true;
        ImGui::PopStyleColor(3);
        if (ui::dialog_escape_pressed())
            keep_open = false;
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);

    if (do_copy)
    {
        if (copy_table(*figure,
                       options(),
                       toasts_,
                       [](const char* text) { ImGui::SetClipboardText(text); }))
            keep_open = false;
    }
    if (do_export)
    {
        std::string stem = host_.default_stem ? host_.default_stem() : std::string();
        if (stem.empty())
            stem = "spectra_data";
        ask_save_path_async("Export CSV Data",
                            csv_export_name(*figure, stem),
                            {"*.csv"},
                            "CSV file",
                            host_.start_dir ? host_.start_dir() : std::string(),
                            [this](const std::string& chosen)
                            {
                                std::string path = chosen;
                                if (std::filesystem::path(path).extension().empty())
                                    path += ".csv";
                                pending_path_ = path;
                            });
    }
    if (!keep_open)
        close();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
