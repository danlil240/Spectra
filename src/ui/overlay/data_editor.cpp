#ifdef SPECTRA_USE_IMGUI

    #include "data_editor.hpp"

    #include <algorithm>
    #include <cmath>
    #include <cstdlib>
    #include <cstring>
    #include <format>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>

    #include "imgui.h"
    #include "imgui_internal.h"

    #include "core/stored_samples.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/readout_format.hpp"
    #include "ui/theme/icons.hpp"
    #include "core/bidi.hpp"
    #include "ui/theme/theme.hpp"

namespace spectra::ui
{

// ────────────────────────────────────────────────────────────────────────────
// Helpers
// ────────────────────────────────────────────────────────────────────────────

namespace
{

// Detect if an AxesBase is 3D
bool is_axes_3d(AxesBase* ab)
{
    return dynamic_cast<Axes3D*>(ab) != nullptr;
}

// Get series type label
const char* series_type_label(const Series* s)
{
    if (dynamic_cast<const LineSeries*>(s))
        return "Line";
    if (dynamic_cast<const ScatterSeries*>(s))
        return "Scatter";
    if (dynamic_cast<const LineSeries3D*>(s))
        return "Line3D";
    if (dynamic_cast<const ScatterSeries3D*>(s))
        return "Scatter3D";
    if (dynamic_cast<const SurfaceSeries*>(s))
        return "Surface";
    if (dynamic_cast<const MeshSeries*>(s))
        return "Mesh";
    return "Unknown";
}

// Get point count for any series type
size_t get_point_count(const Series* s)
{
    if (auto* ls = dynamic_cast<const LineSeries*>(s))
        return ls->point_count();
    if (auto* ss = dynamic_cast<const ScatterSeries*>(s))
        return ss->point_count();
    if (auto* ls3 = dynamic_cast<const LineSeries3D*>(s))
        return ls3->point_count();
    if (auto* ss3 = dynamic_cast<const ScatterSeries3D*>(s))
        return ss3->point_count();
    return 0;
}

// Check if series has 3D data
bool is_series_3d(Series* s)
{
    return dynamic_cast<LineSeries3D*>(s) != nullptr
           || dynamic_cast<ScatterSeries3D*>(s) != nullptr;
}

// Build a de-duplicated list of all axes (2D from axes_, 3D from all_axes_)
std::vector<AxesBase*> build_unified_axes(Figure& figure)
{
    std::vector<AxesBase*> result;
    for (auto& ax : figure.axes_mut())
    {
        if (ax)
            result.push_back(ax.get());
    }
    for (auto& ax : figure.all_axes_mut())
    {
        if (ax)
        {
            bool already = false;
            for (auto* u : result)
            {
                if (u == ax.get())
                {
                    already = true;
                    break;
                }
            }
            if (!already)
                result.push_back(ax.get());
        }
    }
    return result;
}

}   // namespace

// ────────────────────────────────────────────────────────────────────────────
// Public
// ────────────────────────────────────────────────────────────────────────────

void DataEditor::set_fonts(ImFont* body, ImFont* heading, ImFont* title)
{
    font_body_    = body;
    font_heading_ = heading;
    font_title_   = title;
}

// Row number cell: greyed (TextDisabled), or in the values' text colour on
// the highlighted row so it stays readable on the highlight.
static void draw_row_index(int row, bool highlighted)
{
    const std::string text = std::to_string(row);
    if (highlighted)
        ImGui::TextUnformatted(text.c_str());
    else
        ImGui::TextDisabled("%s", text.c_str());
}

void DataEditor::set_highlighted_point(const Series* series, size_t point_index)
{
    highlighted_series_      = series;
    highlighted_point_index_ = point_index;
}

void DataEditor::commit_samples(Series&                      series,
                                size_t                       point,
                                std::string                  label,
                                const std::function<void()>& change)
{
    // One undo step by node ID: a Points op rewrites the point in place (the
    // series keeps its object, its data tips and selection).
    const auto rewrite = [&](StructureChange& told)
    {
        keep_points(series, point, 1);   // the undo's Points op holds it
        change();
        told.points.push_back({&series, point, 1});
    };
    if (undo_mgr_ && drawn_figure_)
        edit_structure(undo_mgr_, *drawn_figure_, std::move(label), rewrite);
    else
    {
        StructureChange none;
        rewrite(none);
    }
}

bool DataEditor::draw_edit_field(const char* id)
{
    ImGui::SetNextItemWidth(-1);
    if (edit_just_started_)
    {
        ImGui::SetKeyboardFocusHere();
        edit_just_started_ = false;
    }
    const bool enter_pressed =
        ImGui::InputText(id,
                         edit_buf_,
                         sizeof(edit_buf_),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

    // The first click of a double click opened the field, and its second click
    // makes ImGui select a word of the number ("0." of 0.0699): select all again.
    // The lock keeps it so while the button is down and the mouse moves a little.
    // Clicks after a pause (their count starts at 1 again) are the field's own.
    const int clicks = ImGui::GetMouseClickedCount(ImGuiMouseButton_Left);
    if (clicks == 1)
        edit_first_clicks_ = false;
    if (clicks > 1 && edit_first_clicks_ && ImGui::IsItemActive())
    {
        if (ImGuiInputTextState* state = ImGui::GetInputTextState(ImGui::GetItemID()))
        {
            state->SelectAll();
            state->SelectedAllMouseLock = true;
        }
    }
    return enter_pressed;
}

void DataEditor::draw(Figure& figure)
{
    drawn_figure_ = &figure;
    // Title
    if (font_title_)
        ImGui::PushFont(font_title_);
    ImGui::TextUnformatted("Data Editor");
    if (font_title_)
        ImGui::PopFont();

    widgets::small_spacing();
    widgets::separator();
    widgets::section_spacing();

    // Build a unified list of axes pointers (2D from axes_, 3D from all_axes_)
    std::vector<AxesBase*> unified_axes = build_unified_axes(figure);

    // Axes selector
    draw_axes_selector(figure);

    if (unified_axes.empty())
    {
        ImGui::TextColored(ImVec4(theme().text_secondary.r,
                                  theme().text_secondary.g,
                                  theme().text_secondary.b,
                                  0.7f),
                           "No axes in this figure.");
        return;
    }

    int axes_idx = selected_axes_;
    if (axes_idx < 0 || axes_idx >= static_cast<int>(unified_axes.size()))
        axes_idx = 0;

    AxesBase* ab = unified_axes[axes_idx];
    if (!ab)
        return;

    widgets::small_spacing();

    // Series selector
    draw_series_selector(*ab);

    widgets::small_spacing();
    widgets::separator();
    widgets::section_spacing();

    // Draw data tables
    auto& series_vec = ab->series();
    if (series_vec.empty())
    {
        ImGui::TextColored(ImVec4(theme().text_secondary.r,
                                  theme().text_secondary.g,
                                  theme().text_secondary.b,
                                  0.7f),
                           "No series in this axes.");
        return;
    }

    bool show_3d = is_axes_3d(ab);
    // The "Points" line above each table.
    const float points_row_h = ImGui::GetTextLineHeightWithSpacing() + 2.0f * tokens::SPACE_4;

    if (selected_series_ >= 0 && selected_series_ < static_cast<int>(series_vec.size()))
    {
        // Single series
        Series*     s       = series_vec[selected_series_].get();
        const float table_h = data_table_height(ImGui::GetContentRegionAvail().y, points_row_h, 1);
        if (s)
        {
            if (show_3d || is_series_3d(s))
                draw_data_table_3d(*s, selected_series_, table_h);
            else
                draw_data_table_2d(*s, selected_series_, table_h);
        }
    }
    else
    {
        // All series
        const auto header_of = [&](int i)
        {
            const Series* s = series_vec[i].get();
            return std::format("{} ({}) [{} pts]##series_{}",
                               s->label().empty() ? "Unnamed" : visual_order(s->label()),
                               series_type_label(s),
                               get_point_count(s),
                               i);
        };
        // The open tables share what the headers leave of the panel.
        int sections = 0;
        int open     = 0;
        for (int i = 0; i < static_cast<int>(series_vec.size()); ++i)
        {
            if (!series_vec[i])
                continue;
            ++sections;
            const auto it = section_open_.find(header_of(i));
            open += it == section_open_.end() || it->second ? 1 : 0;
        }
        const float header_h =
            ImGui::GetFrameHeightWithSpacing() + tokens::SPACE_4 + tokens::SPACE_2;
        const float table_h = data_table_height(
            ImGui::GetContentRegionAvail().y - header_h * static_cast<float>(sections),
            points_row_h,
            open);
        for (int i = 0; i < static_cast<int>(series_vec.size()); ++i)
        {
            Series* s = series_vec[i].get();
            if (!s)
                continue;

            const std::string header_buf = header_of(i);
            auto [it, inserted]          = section_open_.try_emplace(header_buf, true);
            bool& sec_open               = it->second;
            if (widgets::section_header(header_buf.c_str(), &sec_open, font_heading_))
            {
                if (widgets::begin_animated_section(header_buf.c_str()))
                {
                    if (show_3d || is_series_3d(s))
                        draw_data_table_3d(*s, i, table_h);
                    else
                        draw_data_table_2d(*s, i, table_h);
                    widgets::end_animated_section();
                }
            }

            widgets::small_spacing();
        }
    }
}

// ────────────────────────────────────────────────────────────────────────────
// Axes selector
// ────────────────────────────────────────────────────────────────────────────

void DataEditor::draw_axes_selector(Figure& figure)
{
    std::vector<AxesBase*> unified = build_unified_axes(figure);

    if (unified.size() <= 1)
        return;   // No need for selector with single axes

    if (font_heading_)
        ImGui::PushFont(font_heading_);
    ImGui::TextColored(
        ImVec4(theme().text_secondary.r, theme().text_secondary.g, theme().text_secondary.b, 1.0f),
        "SUBPLOT");
    if (font_heading_)
        ImGui::PopFont();

    widgets::small_spacing();

    int current = (selected_axes_ >= 0 && selected_axes_ < static_cast<int>(unified.size()))
                      ? selected_axes_
                      : 0;

    // Build combo items
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_SM);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(tokens::SPACE_3, tokens::SPACE_2));

    ImGui::SetNextItemWidth(-1);
    std::string preview;
    {
        AxesBase*   ab    = unified[current];
        bool        is_3d = is_axes_3d(ab);
        const char* title = ab->title().empty() ? "Untitled" : ab->title().c_str();
        preview           = std::format("Axes {}: {}{}", current + 1, title, is_3d ? " (3D)" : "");
    }

    if (ImGui::BeginCombo("##axes_select", preview.c_str()))
    {
        for (int i = 0; i < static_cast<int>(unified.size()); ++i)
        {
            AxesBase*   ab    = unified[i];
            bool        is_3d = is_axes_3d(ab);
            const char* title = ab->title().empty() ? "Untitled" : ab->title().c_str();

            const std::string item_buf = std::format("Axes {}: {}{} ({} series)",
                                                     i + 1,
                                                     title,
                                                     is_3d ? " (3D)" : "",
                                                     ab->series().size());

            bool selected = (i == current);
            if (ImGui::Selectable(item_buf.c_str(), selected))
            {
                selected_axes_   = i;
                selected_series_ = -1;   // Reset series selection
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::PopStyleVar(2);
}

// ────────────────────────────────────────────────────────────────────────────
// Series selector
// ────────────────────────────────────────────────────────────────────────────

void DataEditor::draw_series_selector(AxesBase& axes)
{
    auto& series_vec = axes.series();
    if (series_vec.empty())
        return;

    if (font_heading_)
        ImGui::PushFont(font_heading_);
    ImGui::TextColored(
        ImVec4(theme().text_secondary.r, theme().text_secondary.g, theme().text_secondary.b, 1.0f),
        "SERIES");
    if (font_heading_)
        ImGui::PopFont();

    widgets::small_spacing();

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, tokens::RADIUS_SM);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(tokens::SPACE_3, tokens::SPACE_2));

    int current = selected_series_;

    std::string preview;
    if (current >= 0 && current < static_cast<int>(series_vec.size()))
    {
        Series*           s   = series_vec[current].get();
        const std::string lbl = (s && !s->label().empty()) ? visual_order(s->label()) : "Unnamed";
        preview               = std::format("{} ({})", lbl, series_type_label(s));
    }
    else
    {
        preview = std::format("All Series ({})", series_vec.size());
    }

    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##series_select", preview.c_str()))
    {
        // "All" option
        {
            bool              selected = (current < 0);
            const std::string all_buf  = std::format("All Series ({})", series_vec.size());
            if (ImGui::Selectable(all_buf.c_str(), selected))
                selected_series_ = -1;
            if (selected)
                ImGui::SetItemDefaultFocus();
        }

        ImGui::Separator();

        for (int i = 0; i < static_cast<int>(series_vec.size()); ++i)
        {
            Series* s = series_vec[i].get();
            if (!s)
                continue;
            const std::string lbl = s->label().empty() ? "Unnamed" : visual_order(s->label());

            // Color swatch before label
            auto   c = s->color();
            ImVec4 col(c.r, c.g, c.b, c.a);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextUnformatted("\xe2\x96\x88");   // Unicode full block
            ImGui::PopStyleColor();
            ImGui::SameLine();

            const std::string item_buf = std::format("{} ({}, {} pts)##s_{}",
                                                     lbl,
                                                     series_type_label(s),
                                                     get_point_count(s),
                                                     i);

            bool selected = (i == current);
            if (ImGui::Selectable(item_buf.c_str(), selected))
                selected_series_ = i;
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::PopStyleVar(2);
}

// ────────────────────────────────────────────────────────────────────────────
// 2D Data Table (X, Y columns)
// ────────────────────────────────────────────────────────────────────────────

void DataEditor::draw_data_table_2d(Series& series, int series_idx, float table_h)
{
    const data::SampleView x_data   = detail::stored_x(series);
    const data::SampleView y_data   = detail::stored_y(series);
    bool                   editable = true;

    if (!dynamic_cast<LineSeries*>(&series) && !dynamic_cast<ScatterSeries*>(&series))
    {
        ImGui::TextColored(ImVec4(theme().text_secondary.r,
                                  theme().text_secondary.g,
                                  theme().text_secondary.b,
                                  0.7f),
                           "Tabular view not available for this series type.");
        return;
    }

    size_t count = std::min(x_data.size(), y_data.size());
    if (count == 0)
    {
        ImGui::TextDisabled("Empty series");
        return;
    }

    const double x_off = series.x_offset();
    const double y_off = series.y_offset();

    auto select_row = [&](int row)
    {
        highlighted_series_      = &series;
        highlighted_point_index_ = static_cast<size_t>(row);
        if (on_point_selected_)
            on_point_selected_(&series, static_cast<size_t>(row));
    };

    auto commit_point = [&](int row, int col, double parsed_val)
    {
        // An edited sample of a series of floats is a float like the others.
        const auto&  column = col == 0 ? x_data : y_data;
        const double exact  = parsed_val - (col == 0 ? x_off : y_off);
        const double new_stored =
            column.has_doubles() ? exact : static_cast<double>(static_cast<float>(exact));
        const size_t idx = static_cast<size_t>(row);
        if (!std::isfinite(new_stored) || new_stored == column[idx])
            return;

        const double x         = col == 0 ? new_stored : x_data[idx];
        const double y         = col == 1 ? new_stored : y_data[idx];
        auto         apply_val = [&series, idx, x, y]()
        {
            if (auto* ls = dynamic_cast<LineSeries*>(&series))
                detail::StoredSamples::set_point(*ls, idx, x, y);
            else if (auto* ss = dynamic_cast<ScatterSeries*>(&series))
                detail::StoredSamples::set_point(*ss, idx, x, y);
        };

        commit_samples(series,
                       idx,
                       std::format("Edit {}[{}]", col == 0 ? "X" : "Y", row),
                       apply_val);
    };

    const auto sample_text = [](const auto& column, int row, double offset)
    { return format_sample(column[static_cast<size_t>(row)], offset, !column.has_doubles()); };

    auto draw_cell = [&](int row, int col, const std::string& text, const char* prefix)
    {
        const std::string cell_id = std::format("##{}_{}_{}", prefix, series_idx, row);
        const bool        is_editing =
            (editing_ && edit_row_ == row && edit_col_ == col && edit_series_ == series_idx);

        if (is_editing)
        {
            const bool enter_pressed = draw_edit_field(cell_id.c_str());
            const bool esc_pressed   = ImGui::IsKeyPressed(ImGuiKey_Escape);
            const bool deactivated   = ImGui::IsItemDeactivated();
            const bool edited_blur   = ImGui::IsItemDeactivatedAfterEdit();

            if (esc_pressed)
            {
                editing_ = false;
            }
            else if (enter_pressed || edited_blur)
            {
                char*  endp = nullptr;
                double val  = std::strtod(edit_buf_, &endp);
                if (endp != edit_buf_ && std::isfinite(val))
                    commit_point(row, col, val);
                editing_ = false;
            }
            else if (deactivated)
            {
                editing_ = false;
            }
        }
        else
        {
            ImGui::TextUnformatted(text.c_str());
            if (editable && ImGui::IsItemClicked())
            {
                select_row(row);
                editing_           = true;
                edit_just_started_ = true;
                edit_first_clicks_ = true;
                edit_row_          = row;
                edit_col_          = col;
                edit_series_       = series_idx;
                std::strncpy(edit_buf_, text.c_str(), sizeof(edit_buf_) - 1);
                edit_buf_[sizeof(edit_buf_) - 1] = '\0';
            }
        }
    };

    // Info row
    const std::string count_buf = std::format("{} points", count);
    widgets::info_row("Points", count_buf.c_str());
    widgets::small_spacing();

    // Table with clipper for large datasets
    const std::string table_id = std::format("##data_table_2d_{}", series_idx);

    ImGuiTableFlags table_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY
                                  | ImGuiTableFlags_SizingStretchProp;

    if (ImGui::BeginTable(table_id.c_str(), 3, table_flags, ImVec2(0, table_h)))
    {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("X", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Y", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        // Use clipper for performance with large datasets
        ImU32            highlight_col = IM_COL32(static_cast<int>(theme().accent_subtle.r * 255),
                                       static_cast<int>(theme().accent_subtle.g * 255),
                                       static_cast<int>(theme().accent_subtle.b * 255),
                                       96);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(count));
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                ImGui::TableNextRow();

                bool is_row_highlighted = (highlighted_series_ == &series
                                           && highlighted_point_index_ == static_cast<size_t>(row));
                if (is_row_highlighted)
                {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, highlight_col);
                }

                // Row index: greyed, except on the highlighted row, where the
                // grey on the accent tint fell to ~2.5:1 (QA S4-26).
                ImGui::TableSetColumnIndex(0);
                draw_row_index(row, is_row_highlighted);
                if (ImGui::IsItemClicked())
                    select_row(row);

                // X value
                ImGui::TableSetColumnIndex(1);
                draw_cell(row, 0, sample_text(x_data, row, x_off), "x");

                // Y value
                ImGui::TableSetColumnIndex(2);
                draw_cell(row, 1, sample_text(y_data, row, y_off), "y");
            }
        }
        ImGui::EndTable();
    }
}

// ────────────────────────────────────────────────────────────────────────────
// 3D Data Table (X, Y, Z columns)
// ────────────────────────────────────────────────────────────────────────────

void DataEditor::draw_data_table_3d(Series& series, int series_idx, float table_h)
{
    // Get data spans
    SampleChunk x_data;
    SampleChunk y_data;
    SampleChunk z_data;

    if (auto* ls = dynamic_cast<LineSeries3D*>(&series))
    {
        x_data = ls->x_samples();
        y_data = ls->y_samples();
        z_data = ls->z_samples();
    }
    else if (auto* ss = dynamic_cast<ScatterSeries3D*>(&series))
    {
        x_data = ss->x_samples();
        y_data = ss->y_samples();
        z_data = ss->z_samples();
    }
    else if (auto* surf = dynamic_cast<SurfaceSeries*>(&series))
    {
        // Surface: show grid data (x_grid, y_grid, z_values)
        x_data = surf->x_grid_samples();
        y_data = surf->y_grid_samples();
        z_data = surf->z_samples();

        // Surface has different layout — show info
        const std::string info = std::format("{} x {} grid ({} z-values)",
                                             surf->rows(),
                                             surf->cols(),
                                             surf->z_values().size());
        widgets::info_row("Grid", info.c_str());
        widgets::small_spacing();

        // Show z_values table only for surface
        if (z_data.empty())
        {
            ImGui::TextDisabled("Empty surface data");
            return;
        }

        const std::string table_id = std::format("##data_table_surf_{}", series_idx);

        ImGuiTableFlags table_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                      | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY
                                      | ImGuiTableFlags_SizingStretchProp;

        if (ImGui::BeginTable(table_id.c_str(), 4, table_flags, ImVec2(0, table_h)))
        {
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 40.0f);
            ImGui::TableSetupColumn("Row", ImGuiTableColumnFlags_WidthFixed, 40.0f);
            ImGui::TableSetupColumn("Col", ImGuiTableColumnFlags_WidthFixed, 40.0f);
            ImGui::TableSetupColumn("Z", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();

            int cols = surf->cols();
            // int rows = surf->rows();
            int total = static_cast<int>(z_data.size());

            ImGuiListClipper clipper;
            clipper.Begin(total);
            while (clipper.Step())
            {
                for (int idx = clipper.DisplayStart; idx < clipper.DisplayEnd; ++idx)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextDisabled("%d", idx);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%d", cols > 0 ? idx / cols : 0);
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%d", cols > 0 ? idx % cols : 0);
                    ImGui::TableSetColumnIndex(3);
                    const std::string val_buf =
                        format_readout_value(z_data[idx], z_data.doubles().empty() ? 6 : 12);
                    ImGui::TextUnformatted(val_buf.c_str());
                }
            }
            ImGui::EndTable();
        }
        return;
    }
    else
    {
        ImGui::TextColored(ImVec4(theme().text_secondary.r,
                                  theme().text_secondary.g,
                                  theme().text_secondary.b,
                                  0.7f),
                           "Tabular view not available for this series type.");
        return;
    }

    size_t count = std::min({x_data.size(), y_data.size(), z_data.size()});
    if (count == 0)
    {
        ImGui::TextDisabled("Empty series");
        return;
    }

    auto select_row = [&](int row)
    {
        highlighted_series_      = &series;
        highlighted_point_index_ = static_cast<size_t>(row);
        if (on_point_selected_)
            on_point_selected_(&series, static_cast<size_t>(row));
    };

    // Info row
    const std::string count_buf = std::format("{} points", count);
    widgets::info_row("Points", count_buf.c_str());
    widgets::small_spacing();

    // Table with clipper for large datasets
    const std::string table_id = std::format("##data_table_3d_{}", series_idx);

    ImGuiTableFlags table_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY
                                  | ImGuiTableFlags_SizingStretchProp;

    auto commit_point_3d = [&](int row, int col, double parsed_val)
    {
        const auto   idx = static_cast<size_t>(row);
        const double old = col == 0 ? x_data[idx] : (col == 1 ? y_data[idx] : z_data[idx]);
        if (!std::isfinite(parsed_val) || parsed_val == old)
            return;

        auto apply_val = [&series, idx, col](double v)
        {
            if (auto* ls = dynamic_cast<LineSeries3D*>(&series))
            {
                if (col == 0)
                    ls->set_point_x(idx, v);
                else if (col == 1)
                    ls->set_point_y(idx, v);
                else
                    ls->set_point_z(idx, v);
            }
            else if (auto* ss = dynamic_cast<ScatterSeries3D*>(&series))
            {
                if (col == 0)
                    ss->set_point_x(idx, v);
                else if (col == 1)
                    ss->set_point_y(idx, v);
                else
                    ss->set_point_z(idx, v);
            }
        };

        const char* axis = (col == 0) ? "X" : (col == 1 ? "Y" : "Z");
        commit_samples(series,
                       idx,
                       std::format("Edit {}[{}]", axis, row),
                       [&]() { apply_val(parsed_val); });
    };

    const auto sample_text = [](const SampleChunk& column, int row)
    { return format_sample(column[static_cast<size_t>(row)], 0.0, column.doubles().empty()); };

    auto draw_cell_3d = [&](int row, int col, const std::string& text, const char* prefix)
    {
        const std::string cell_id = std::format("##{}_{}_{}", prefix, series_idx, row);
        const bool        is_editing =
            (editing_ && edit_row_ == row && edit_col_ == col && edit_series_ == series_idx);

        if (is_editing)
        {
            const bool enter_pressed = draw_edit_field(cell_id.c_str());
            const bool esc_pressed   = ImGui::IsKeyPressed(ImGuiKey_Escape);
            const bool deactivated   = ImGui::IsItemDeactivated();
            const bool edited_blur   = ImGui::IsItemDeactivatedAfterEdit();

            if (esc_pressed)
            {
                editing_ = false;
            }
            else if (enter_pressed || edited_blur)
            {
                char*  endp = nullptr;
                double val  = std::strtod(edit_buf_, &endp);
                if (endp != edit_buf_ && std::isfinite(val))
                    commit_point_3d(row, col, val);
                editing_ = false;
            }
            else if (deactivated)
            {
                editing_ = false;
            }
        }
        else
        {
            ImGui::TextUnformatted(text.c_str());
            if (ImGui::IsItemClicked())
            {
                select_row(row);
                editing_           = true;
                edit_just_started_ = true;
                edit_first_clicks_ = true;
                edit_row_          = row;
                edit_col_          = col;
                edit_series_       = series_idx;
                std::strncpy(edit_buf_, text.c_str(), sizeof(edit_buf_) - 1);
                edit_buf_[sizeof(edit_buf_) - 1] = '\0';
            }
        }
    };

    if (ImGui::BeginTable(table_id.c_str(), 4, table_flags, ImVec2(0, table_h)))
    {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("X", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Y", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Z", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        ImU32            highlight_col = IM_COL32(static_cast<int>(theme().accent_subtle.r * 255),
                                       static_cast<int>(theme().accent_subtle.g * 255),
                                       static_cast<int>(theme().accent_subtle.b * 255),
                                       96);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(count));
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                ImGui::TableNextRow();

                bool is_row_highlighted = (highlighted_series_ == &series
                                           && highlighted_point_index_ == static_cast<size_t>(row));
                if (is_row_highlighted)
                {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, highlight_col);
                }

                // Row index: greyed, except on the highlighted row, where the
                // grey on the accent tint fell to ~2.5:1 (QA S4-26).
                ImGui::TableSetColumnIndex(0);
                draw_row_index(row, is_row_highlighted);
                if (ImGui::IsItemClicked())
                    select_row(row);

                // X, Y, Z values
                ImGui::TableSetColumnIndex(1);
                draw_cell_3d(row, 0, sample_text(x_data, row), "x3");
                ImGui::TableSetColumnIndex(2);
                draw_cell_3d(row, 1, sample_text(y_data, row), "y3");
                ImGui::TableSetColumnIndex(3);
                draw_cell_3d(row, 2, sample_text(z_data, row), "z3");
            }
        }
        ImGui::EndTable();
    }
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
