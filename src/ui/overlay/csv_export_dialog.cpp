#ifdef SPECTRA_USE_IMGUI

    #include "csv_export_dialog.hpp"

    #include <imgui.h>
    #include <spectra/figure.hpp>

    #include <filesystem>

    #include "ui/dialogs/file_dialog.hpp"
    #include "ui/imgui/widgets.hpp"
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
    if (toasts)
    {
        std::string detail = options.x_range_set          ? "Selected x-range, tab-separated"
                             : options.visible_range_only ? "Visible x-range, tab-separated"
                                                          : "All rows, tab-separated";
        if (large_paste_may_fail() && tsv.size() > LARGE_PASTE_BYTES)
        {
            // Pasting still works in most apps, so the copy is made; Tk-based
            // and older X11 apps get nothing, and this says where to go instead.
            detail += ". Some apps cannot paste this much; File > Export > CSV Data "
                      "writes it to a file.";
            const uint64_t id = toasts->info("Copied " + describe_table(stats), detail);
            toasts->set_lifetime(id, 8.0f);
        }
        else
        {
            toasts->success("Copied " + describe_table(stats), detail);
        }
    }
    return true;
}

void CsvExportDialog::export_to(const Figure& figure, const std::string& path)
{
    const std::string name = std::filesystem::path(path).filename().string();
    SeriesTableStats  stats;
    std::string       error;
    if (export_figure_csv(figure, path, options(), &stats, &error))
    {
        if (host_.on_exported)
            host_.on_exported(path);
        if (toasts_)
            toasts_->success(
                "Exported " + name,
                describe_table(stats)
                    + (visible_only_ ? std::string(" (visible x-range)") : std::string()));
        close();
    }
    else if (toasts_)
    {
        toasts_->error("Could not export CSV", error);
    }
}

namespace
{
CsvExportOptions region_options(const Axes* axes, double x_min, double x_max)
{
    CsvExportOptions o;
    o.only_axes   = axes;
    o.x_range_set = true;
    o.x_min       = x_min;
    o.x_max       = x_max;
    return o;
}
}   // namespace

void CsvExportDialog::copy_region(const Figure& figure,
                                  const Axes*   axes,
                                  double        x_min,
                                  double        x_max)
{
    copy_table(figure,
               region_options(axes, x_min, x_max),
               toasts_,
               [](const char* text) { ImGui::SetClipboardText(text); });
}

void CsvExportDialog::export_region(const Axes* axes, double x_min, double x_max)
{
    region_options_  = region_options(axes, x_min, x_max);
    std::string stem = host_.default_stem ? host_.default_stem() : std::string();
    if (stem.empty())
        stem = "spectra_data";
    ask_save_path_async("Export Selected Range as CSV",
                        stem + "_roi.csv",
                        {"*.csv"},
                        "CSV file",
                        host_.start_dir ? host_.start_dir() : std::string(),
                        [this](const std::string& chosen)
                        {
                            std::string path = chosen;
                            if (std::filesystem::path(path).extension().empty())
                                path += ".csv";
                            region_path_ = path;
                        });
}

void CsvExportDialog::draw(Figure* figure)
{
    if (!region_path_.empty())
    {
        const std::string path = std::move(region_path_);
        region_path_.clear();
        SeriesTableStats stats;
        std::string      error;
        if (figure && export_figure_csv(*figure, path, region_options_, &stats, &error))
        {
            if (host_.on_exported)
                host_.on_exported(path);
            if (toasts_)
                toasts_->success("Exported " + std::filesystem::path(path).filename().string(),
                                 describe_table(stats) + " (selected x-range)");
        }
        else if (toasts_)
        {
            toasts_->error("Could not export CSV", error);
        }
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
        export_to(*figure, path);
        if (!open_)
            return;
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
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
    bool keep_open = true;
    bool do_copy   = false;
    bool do_export = false;
    if (ImGui::Begin("Export CSV Data###spectra_csv_export",
                     &keep_open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize
                         | ImGuiWindowFlags_NoSavedSettings))
    {
        const size_t n_selected = host_.selected_series ? host_.selected_series().size() : 0;
        if (n_selected == 0)
            selected_only_ = false;

        ui::widgets::checkbox_field("Visible x-range only", visible_only_);
        ui::widgets::checkbox_field("Shared x column", shared_x_);
        ImGui::BeginDisabled(n_selected == 0);
        ui::widgets::checkbox_field("Selected series only", selected_only_);
        ImGui::EndDisabled();

        // What the file will hold.
        SeriesTableStats stats;
        {
            // Count without building the text: an empty-separator pass is
            // still O(rows), so only the header-level facts are shown live.
            CsvExportOptions           o = options();
            std::vector<const Series*> counted;
            for (const auto& ax : figure->axes())
            {
                if (!ax)
                    continue;
                for (const auto& sp : ax->series())
                {
                    if (!sp)
                        continue;
                    if (!dynamic_cast<const LineSeries*>(sp.get())
                        && !dynamic_cast<const ScatterSeries*>(sp.get()))
                        continue;
                    if (!o.only_series.empty()
                        && std::find(o.only_series.begin(), o.only_series.end(), sp.get())
                               == o.only_series.end())
                        continue;
                    counted.push_back(sp.get());
                }
            }
            stats.series = counted.size();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary));
        ImGui::Text("%zu series%s",
                    stats.series,
                    visible_only_ ? ", rows inside the current x-range" : ", all rows");
        ImGui::PopStyleColor();
        ImGui::Spacing();

        const float button_w = 96.0f;
        if (ImGui::Button("Cancel", ImVec2(button_w, 0.0f)))
            keep_open = false;
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button("Copy", ImVec2(button_w, 0.0f)))
            do_copy = true;
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(c.accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::to_imvec4(c.accent_hover));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_inverse));
        if (ImGui::Button("Export...", ImVec2(button_w, 0.0f)))
            do_export = true;
        ImGui::PopStyleColor(3);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape) && ImGui::IsWindowFocused())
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
                            stem + ".csv",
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
