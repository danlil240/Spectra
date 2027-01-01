#ifdef SPECTRA_USE_IMGUI

    #include "data_editor.hpp"

    #include <algorithm>
    #include <cctype>
    #include <cmath>
    #include <cstdlib>
    #include <cstring>
    #include <format>
    #include <limits>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/chunked_series.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>
    #include <spectra/series_image.hpp>
    #include <spectra/series_shapes.hpp>
    #include <spectra/series_states.hpp>
    #include <spectra/series_stats.hpp>
    #include <utility>

    #include "imgui.h"
    #include "imgui_internal.h"

    #include "core/data_binding.hpp"
    #include "core/stored_samples.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/readout_format.hpp"
    #include "ui/theme/icons.hpp"
    #include "core/bidi.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/overlay/overlay_scale.hpp"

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
    if (dynamic_cast<const LineSeries*>(s) || dynamic_cast<const ChunkedLineSeries*>(s))
        return "Line";
    if (dynamic_cast<const ScatterSeries*>(s))
        return "Scatter";
    if (dynamic_cast<const StateSeries*>(s))
        return "States";
    if (dynamic_cast<const LineSeries3D*>(s))
        return "3D Line";
    if (dynamic_cast<const ScatterSeries3D*>(s))
        return "3D Scatter";
    if (dynamic_cast<const SurfaceSeries*>(s))
        return "Surface";
    if (dynamic_cast<const MeshSeries*>(s))
        return "Mesh";
    if (dynamic_cast<const BarSeries*>(s))
        return "Bar";
    if (dynamic_cast<const HistogramSeries*>(s))
        return "Histogram";
    if (dynamic_cast<const StemSeries*>(s))
        return "Stem Plot";
    if (dynamic_cast<const BoxPlotSeries*>(s))
        return "Box Plot";
    if (dynamic_cast<const ViolinSeries*>(s))
        return "Violin Plot";
    if (dynamic_cast<const BandSeries*>(s))
        return "Band";
    if (dynamic_cast<const ImageSeries*>(s))
        return "Image";
    if (dynamic_cast<const ContourSeries*>(s))
        return "Contour";
    if (dynamic_cast<const ShapeSeries*>(s))
        return "Shapes";
    return "Custom";
}

// "50,000 points"; empty for a series that is not a list of points.
std::string amount_text(const Series* s)
{
    size_t      n    = 0;
    const char* what = "point";
    if (auto* ls = dynamic_cast<const LineSeries*>(s))
        n = ls->point_count();
    else if (auto* cs = dynamic_cast<const ChunkedLineSeries*>(s))
        n = cs->point_count();
    else if (auto* ss = dynamic_cast<const ScatterSeries*>(s))
        n = ss->point_count();
    else if (auto* states = dynamic_cast<const StateSeries*>(s))
        n = states->point_count();
    else if (auto* ls3 = dynamic_cast<const LineSeries3D*>(s))
        n = ls3->point_count();
    else if (auto* ss3 = dynamic_cast<const ScatterSeries3D*>(s))
        n = ss3->point_count();
    else if (auto* stem = dynamic_cast<const StemSeries*>(s))
        n = stem->stem_x().size();
    else if (auto* band = dynamic_cast<const BandSeries*>(s))
        n = band->sample_count();
    else if (auto* bar = dynamic_cast<const BarSeries*>(s))
    {
        n    = bar->bar_positions().size();
        what = "bar";
    }
    else if (auto* hist = dynamic_cast<const HistogramSeries*>(s))
    {
        n    = hist->raw_values().size();
        what = "value";
    }
    else
        return {};
    std::string text = std::to_string(n);
    for (size_t at = text.size(); at > 3;)
        text.insert(at -= 3, ",");
    return std::format("{} {}{}", text, what, n == 1 ? "" : "s");
}

std::string series_name(const Series* s)
{
    return s->label().empty() ? "Unnamed" : visual_order(s->label());
}

// "temp_c (Line, 50,000 points)"
std::string series_summary(const Series* s)
{
    const std::string amount = amount_text(s);
    return std::format("{} ({}{}{})",
                       series_name(s),
                       series_type_label(s),
                       amount.empty() ? "" : ", ",
                       amount);
}

// Check if series has 3D data
bool is_series_3d(Series* s)
{
    return dynamic_cast<LineSeries3D*>(s) != nullptr
           || dynamic_cast<ScatterSeries3D*>(s) != nullptr;
}

// The series of @p ab, then those on its right Y axis.
std::vector<Series*> series_of(AxesBase& ab)
{
    std::vector<Series*> result;
    const auto           add = [&](AxesBase& axes)
    {
        for (const auto& s : axes.series())
            if (s)
                result.push_back(s.get());
    };
    add(ab);
    if (auto* axes = dynamic_cast<Axes*>(&ab); axes && axes->twin())
        add(*axes->twin());
    return result;
}

// Which subplot it is, in words: its title, its Y label or its first series.
std::string axes_name(AxesBase& ab, size_t number)
{
    std::string name = ab.title();
    if (const auto* axes = dynamic_cast<const Axes*>(&ab); name.empty() && axes)
        name = axes->ylabel();
    if (const auto series = series_of(ab); name.empty() && !series.empty())
        name = series.front()->label();
    return std::format("Axes {}{}{}{}",
                       number,
                       name.empty() ? "" : ": ",
                       visual_order(name),
                       is_axes_3d(&ab) ? " (3D)" : "");
}

// In place of a table.
void draw_no_table(const Series& series)
{
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().text_secondary));
    ImGui::TextWrapped("The values of this series (%s) cannot be shown as a table.",
                       series_type_label(&series));
    ImGui::PopStyleColor();
}

bool same_value(double a, double b)
{
    return a == b || (std::isnan(a) && std::isnan(b));
}

std::string cell_id(int row, int col)
{
    return std::format("##cell_{}_{}", row, col);
}

// Gives the text field @p id the keyboard in the next frame, with its text
// selected, so that no key typed right after goes elsewhere.
void activate_field(ImGuiID id)
{
    ImGuiContext& g        = *ImGui::GetCurrentContext();
    g.NavNextActivateId    = id;
    g.NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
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

void DataEditor::set_highlighted_point(const Series* series, size_t point_index, bool follow)
{
    highlighted_series_      = series;
    highlighted_point_index_ = point_index;
    if (!follow || (shown_series_ == series && shown_point_ == point_index))
        return;
    shown_series_ = series;
    shown_point_  = point_index;
    scroll_to_    = series;
}

void DataEditor::select_row(Series& series, int row)
{
    highlighted_series_      = &series;
    highlighted_point_index_ = static_cast<size_t>(row);
    // The table is where the user is: it does not follow its own choice.
    shown_series_ = &series;
    shown_point_  = highlighted_point_index_;
    if (on_point_selected_)
        on_point_selected_(&series, highlighted_point_index_);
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
        series.set_computed_from({});   // its points are the user's now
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

std::string DataEditor::store_text(const Grid& grid, int row, int col)
{
    std::string text = edit_buf_;
    std::erase_if(text, [](unsigned char c) { return std::isspace(c) != 0; });
    double value = std::numeric_limits<double>::quiet_NaN();
    if (text.empty() || text == "nan" || text == "NaN" || text == "NAN")
    {
        if (col == 0)
            return "Only the values after the first column can be left empty";
    }
    else
    {
        std::ranges::replace(text, ',', '.');
        char* end = nullptr;
        value     = std::strtod(text.c_str(), &end);
        if (*end != '\0' || text.find_first_not_of("0123456789.+-eE") != std::string::npos)
            return std::format("\"{}\" is not a number", typed());
        if (!std::isfinite(value))
            return std::format("{} is too large", typed());
    }
    return grid.store(row, col, value);
}

void DataEditor::draw_edit_field(const Grid& grid, int row, int col)
{
    const bool marked = !edit_refused_.empty();
    if (marked)
    {
        ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(theme().error));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
    }
    ImGui::SetNextItemWidth(-1);
    const bool enter_pressed =
        ImGui::InputText(cell_id(row, col).c_str(),
                         edit_buf_,
                         sizeof(edit_buf_),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    const ImGuiID id     = ImGui::GetItemID();
    const bool    active = ImGui::IsItemActive();
    const bool    left   = ImGui::IsItemDeactivated();
    if (ImGui::IsItemEdited())
        edit_refused_.clear();
    if (marked)
    {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
    if (std::exchange(edit_just_started_, false))
        ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);

    // The first click of a double click opened the field, and its second click
    // makes ImGui select a word of the number ("0." of 0.0699): select all again.
    // The lock keeps it so while the button is down and the mouse moves a little.
    // Clicks after a pause (their count starts at 1 again) are the field's own.
    const int clicks = ImGui::GetMouseClickedCount(ImGuiMouseButton_Left);
    if (clicks == 1)
        edit_first_clicks_ = false;
    if (clicks > 1 && edit_first_clicks_ && active)
    {
        if (ImGuiInputTextState* state = ImGui::GetInputTextState(id))
        {
            state->SelectAll();
            state->SelectedAllMouseLock = true;
        }
    }

    // Enter goes to the cell below, Tab to the next one, the arrows up and down.
    std::optional<std::pair<int, int>> to;
    if (enter_pressed)
        to = {row + 1, col};
    const ImGuiIO& io = ImGui::GetIO();
    if (active && !io.KeyCtrl && !io.KeyAlt)
    {
        const auto pressed = [&](ImGuiKey key)
        {
            ImGui::SetKeyOwner(key, id);   // not ImGui's own Tab
            return ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, id);
        };
        if (pressed(ImGuiKey_Tab))
        {
            if (io.KeyShift)
                to = col > 0 ? std::pair(row, col - 1) : std::pair(row - 1, grid.cols - 1);
            else
                to = col + 1 < grid.cols ? std::pair(row, col + 1) : std::pair(row + 1, 0);
        }
        if (pressed(ImGuiKey_DownArrow) && row + 1 < grid.rows)
            to = {row + 1, col};
        if (pressed(ImGuiKey_UpArrow) && row > 0)
            to = {row - 1, col};
    }
    const bool changed = edit_text_ != edit_buf_;
    if (active && !changed && undo_mgr_ && on_history_)
    {
        // Nothing typed yet: Ctrl+Z is for the value stored last.
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z))
            history_ = History::Undo;
        else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y)
                 || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z))
            history_ = History::Redo;
        if (history_ != History::None)
        {
            editing_ = false;
            ImGui::ClearActiveID();
            return;
        }
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        editing_ = false;
    }
    else if (to || left)
    {
        edit_refused_ = changed ? store_text(grid, row, col) : std::string{};
        if (edit_refused_.empty())
        {
            editing_ = false;
            if (to && to->first >= 0 && to->first < grid.rows)
            {
                select_row(grid.series, to->first);
                open_cell(grid, to->first, to->second);
            }
            else if (to)
            {
                ImGui::ClearActiveID();
            }
        }
        else
        {
            stay_ = true;   // also when another cell was clicked
            if (enter_pressed)
                activate_field(id);
        }
    }

    if (editing_ && !edit_refused_.empty())
    {
        // Under the field, from its right end: the panel is at the window's edge.
        ImGui::SetNextWindowPos(
            ImVec2(ImGui::GetItemRectMax().x,
                   ImGui::GetItemRectMax().y + tokens::SPACE_1 * overlay_scale()),
            ImGuiCond_Always,
            ImVec2(1.0f, 0.0f));
        ImGui::SetTooltip("%s", edit_refused_.c_str());
    }
}

void DataEditor::open_cell(const Grid& grid, int row, int col)
{
    next_ = {&grid.series, row, col, ImGui::GetID(cell_id(row, col).c_str()), grid.text(row, col)};
}

void DataEditor::draw_cell(const Grid& grid, int row, int col)
{
    if (editing_ && edit_series_ == &grid.series && edit_row_ == row && edit_col_ == col)
    {
        draw_edit_field(grid, row, col);
        return;
    }
    const std::string text = grid.text(row, col);
    if (!grid.store)
    {
        ImGui::TextUnformatted(text.c_str());
        return;
    }
    // All of the cell opens the field, up to its borders.
    const ImVec2 padding = ImGui::GetStyle().CellPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(padding.x * 2.0f, padding.y * 2.0f));
    ImGui::Selectable((text + cell_id(row, col)).c_str());
    ImGui::PopStyleVar();
    if (ImGui::IsItemClicked())
    {
        select_row(grid.series, row);
        open_cell(grid, row, col);
        edit_first_clicks_ = true;
    }
}

void DataEditor::draw_grid(const Grid&                     grid,
                           const std::vector<std::string>& names,
                           int                             series_idx,
                           float                           table_h)
{
    const std::string table_id = std::format("##data_table_{}", series_idx);

    ImGuiTableFlags table_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                  | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY
                                  | ImGuiTableFlags_SizingStretchSame;
    if (!ImGui::BeginTable(table_id.c_str(), grid.cols + 1, table_flags, ImVec2(0, table_h)))
        return;
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 40.0f * overlay_scale());
    for (const std::string& name : names)
        ImGui::TableSetupColumn(name.c_str(), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    ImU32     highlight_col = IM_COL32(static_cast<int>(theme().accent_subtle.r * 255),
                                   static_cast<int>(theme().accent_subtle.g * 255),
                                   static_cast<int>(theme().accent_subtle.b * 255),
                                   96);
    const int highlighted =
        highlighted_series_ == &grid.series ? static_cast<int>(highlighted_point_index_) : -1;
    const bool scroll = scroll_to_ == &grid.series && highlighted < grid.rows;

    // Use clipper for performance with large datasets
    ImGuiListClipper clipper;
    clipper.Begin(grid.rows);
    if (scroll)
        clipper.IncludeItemByIndex(highlighted);
    if (editing_ && edit_series_ == &grid.series && edit_row_ < grid.rows)
        clipper.IncludeItemByIndex(edit_row_);   // it keeps what is typed
    while (clipper.Step())
    {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
        {
            ImGui::TableNextRow();
            if (row == highlighted)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, highlight_col);

            // Row index: greyed, except on the highlighted row, where the
            // grey on the accent tint fell to ~2.5:1 (QA S4-26).
            ImGui::TableSetColumnIndex(0);
            draw_row_index(row, row == highlighted);
            if (grid.store && ImGui::IsItemClicked())
                select_row(grid.series, row);
            if (scroll && row == highlighted)
            {
                ImGui::SetScrollHereY(0.5f);
                scroll_to_ = nullptr;
            }

            for (int col = 0; col < grid.cols; ++col)
            {
                ImGui::TableSetColumnIndex(col + 1);
                draw_cell(grid, row, col);
            }
        }
    }
    ImGui::EndTable();
}

void DataEditor::draw(Figure& figure)
{
    stay_    = false;
    history_ = History::None;
    next_.reset();
    draw_contents(figure);

    // At the end of the frame, when the field that the click or the key left
    // has stored its value, wherever it is drawn.
    if (history_ != History::None)
    {
        on_history_(history_ == History::Redo);
    }
    else if (next_ && !stay_)
    {
        editing_           = true;
        edit_just_started_ = true;
        edit_series_       = next_->series;
        edit_row_          = next_->row;
        edit_col_          = next_->col;
        edit_text_         = next_->text;
        edit_refused_.clear();
        std::strncpy(edit_buf_, edit_text_.c_str(), sizeof(edit_buf_) - 1);
        edit_buf_[sizeof(edit_buf_) - 1] = '\0';
        activate_field(next_->id);
    }
}

void DataEditor::draw_contents(Figure& figure)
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

    // A data tip was selected in the plot: its series is shown, at its row.
    for (size_t a = 0; a < unified_axes.size() && scroll_to_; ++a)
    {
        const auto series = series_of(*unified_axes[a]);
        const auto it     = std::ranges::find(series, scroll_to_.get());
        if (it == series.end())
            continue;
        selected_axes_   = static_cast<int>(a);
        selected_series_ = static_cast<int>(it - series.begin());
        break;
    }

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
    const std::vector<Series*> series_vec = series_of(*ab);
    if (series_vec.empty())
    {
        ImGui::TextColored(ImVec4(theme().text_secondary.r,
                                  theme().text_secondary.g,
                                  theme().text_secondary.b,
                                  0.7f),
                           "No series in this axes.");
        return;
    }

    const auto draw_table = [&](int i, float table_h)
    {
        Series& s = *series_vec[static_cast<size_t>(i)];
        if (is_axes_3d(ab) || is_series_3d(&s))
            draw_data_table_3d(s, *ab, i, table_h);
        else
            draw_data_table_2d(s, *ab, i, table_h);
    };
    const int count = static_cast<int>(series_vec.size());
    // The "Grid" line above the table of a surface.
    const bool has_grid_row = std::ranges::any_of(
        series_vec,
        [](const Series* s) { return dynamic_cast<const SurfaceSeries*>(s) != nullptr; });
    const float extra_h = has_grid_row ? ImGui::GetTextLineHeightWithSpacing()
                                             + 2.0f * tokens::SPACE_4 * overlay_scale()
                                       : 0.0f;

    if (selected_series_ >= 0 && selected_series_ < count)
    {
        // Single series
        draw_table(selected_series_,
                   data_table_height(ImGui::GetContentRegionAvail().y, extra_h, 1));
    }
    else
    {
        // All series
        const auto header_of = [&](int i)
        {
            const Series*     s      = series_vec[static_cast<size_t>(i)];
            const std::string type   = series_type_label(s);
            const std::string amount = amount_text(s);
            return std::format("{}{}{}{}##series_{}",
                               series_name(s),
                               type == "Line" ? "" : " (" + type + ")",
                               amount.empty() ? "" : "   ",
                               amount,
                               i);
        };
        // The open tables share what the headers leave of the panel.
        int open = 0;
        for (int i = 0; i < count; ++i)
        {
            const auto it = section_open_.find(header_of(i));
            open += it == section_open_.end() || it->second ? 1 : 0;
        }
        const float header_h = ImGui::GetFrameHeightWithSpacing()
                               + tokens::SPACE_4 * overlay_scale()
                               + tokens::SPACE_2 * overlay_scale();
        const float table_h = data_table_height(
            ImGui::GetContentRegionAvail().y - header_h * static_cast<float>(count),
            extra_h,
            open);
        for (int i = 0; i < count; ++i)
        {
            const std::string header_buf = header_of(i);
            auto [it, inserted]          = section_open_.try_emplace(header_buf, true);
            bool& sec_open               = it->second;
            if (widgets::section_header(header_buf.c_str(), &sec_open, font_heading_, true))
            {
                if (widgets::begin_animated_section(header_buf.c_str()))
                {
                    draw_table(i, table_h);
                    widgets::end_animated_section();
                }
            }

            widgets::small_spacing();
        }
    }
    scroll_to_ = nullptr;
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
    ImGui::PushStyleVar(
        ImGuiStyleVar_FramePadding,
        ImVec2(tokens::SPACE_3 * overlay_scale(), tokens::SPACE_2 * overlay_scale()));

    ImGui::SetNextItemWidth(-1);
    const auto name_of = [&](int i)
    { return axes_name(*unified[static_cast<size_t>(i)], static_cast<size_t>(i) + 1); };

    if (ImGui::BeginCombo("##axes_select", name_of(current).c_str()))
    {
        for (int i = 0; i < static_cast<int>(unified.size()); ++i)
        {
            const std::string item_buf = std::format("{} ({} series)##axes_{}",
                                                     name_of(i),
                                                     series_of(*unified[i]).size(),
                                                     i);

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
    const std::vector<Series*> series_vec = series_of(axes);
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
    ImGui::PushStyleVar(
        ImGuiStyleVar_FramePadding,
        ImVec2(tokens::SPACE_3 * overlay_scale(), tokens::SPACE_2 * overlay_scale()));

    int current = selected_series_;

    std::string preview;
    if (current >= 0 && current < static_cast<int>(series_vec.size()))
    {
        preview = series_summary(series_vec[current]);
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
            const Series* s = series_vec[i];

            // Color swatch before label
            auto   c = s->color();
            ImVec4 col(c.r, c.g, c.b, c.a);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextUnformatted("\xe2\x96\x88");   // Unicode full block
            ImGui::PopStyleColor();
            ImGui::SameLine();

            const std::string item_buf = std::format("{}##s_{}", series_summary(s), i);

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

void DataEditor::draw_data_table_2d(Series&         series,
                                    const AxesBase& axes,
                                    int             series_idx,
                                    float           table_h)
{
    // The columns are named after the data they hold.
    const auto* host   = dynamic_cast<const Axes*>(&axes);
    std::string x_name = host ? host->xlabel() : std::string();
    if (x_name.empty())   // only the lowest of linked subplots has the label
        if (const auto binding = parse_data_binding(series.data_binding()))
            x_name = binding->x_formula.empty() ? binding->x_field : binding->x_formula;
    const std::vector<std::string> names = {
        x_name.empty() ? "X" : visual_order(x_name),
        series.label().empty() ? "Y" : visual_order(series.label())};

    if (const auto* states = dynamic_cast<const StateSeries*>(&series))
    {
        const data::SampleView xs(states->columns().x());
        const bool             doubles = xs.has_doubles();
        const auto             text    = [&](int row, int col)
        {
            const auto idx = static_cast<size_t>(row);
            return col == 0 ? format_sample(xs[idx], series.x_offset(), !doubles)
                            : visual_order(states->name_at(idx));
        };
        draw_grid({series, static_cast<int>(states->point_count()), 2, text, {}},
                  names,
                  series_idx,
                  table_h);
        return;
    }
    if (!dynamic_cast<LineSeries*>(&series) && !dynamic_cast<ScatterSeries*>(&series))
    {
        const std::vector<float>* x = nullptr;
        const std::vector<float>* y = nullptr;
        if (auto* bar = dynamic_cast<BarSeries*>(&series))
        {
            x = &bar->bar_positions();
            y = &bar->bar_heights();
        }
        else if (auto* stem = dynamic_cast<StemSeries*>(&series))
        {
            x = &stem->stem_x();
            y = &stem->stem_y();
        }
        if (!x)
        {
            draw_no_table(series);
            return;
        }
        const auto text = [x, y](int row, int col)
        {
            const auto idx = static_cast<size_t>(row);
            return format_sample((col == 0 ? *x : *y)[idx], 0.0, true);
        };
        draw_grid({series, static_cast<int>(std::min(x->size(), y->size())), 2, text, {}},
                  names,
                  series_idx,
                  table_h);
        return;
    }

    const data::SampleView x_data = detail::stored_x(series);
    const data::SampleView y_data = detail::stored_y(series);
    const size_t           count  = std::min(x_data.size(), y_data.size());
    if (count == 0)
    {
        ImGui::TextDisabled("Empty series");
        return;
    }

    const auto text = [&](int row, int col)
    {
        const auto& column = col == 0 ? x_data : y_data;
        return format_sample(column[static_cast<size_t>(row)],
                             col == 0 ? series.x_offset() : series.y_offset(),
                             !column.has_doubles());
    };
    const auto store = [&](int row, int col, double value) -> std::string
    {
        // An edited sample of a series of floats is a float like the others.
        const auto&  column = col == 0 ? x_data : y_data;
        const double exact  = value - (col == 0 ? series.x_offset() : series.y_offset());
        const double stored =
            column.has_doubles() ? exact : static_cast<double>(static_cast<float>(exact));
        if (std::isinf(stored))
            return std::format("{} is too large", typed());
        const size_t idx = static_cast<size_t>(row);
        if (same_value(stored, column[idx]))
            return {};
        const double x = col == 0 ? stored : x_data[idx];
        const double y = col == 1 ? stored : y_data[idx];
        commit_samples(series,
                       idx,
                       std::format("Edit {}[{}]", col == 0 ? "X" : "Y", row),
                       [&]
                       {
                           if (auto* ls = dynamic_cast<LineSeries*>(&series))
                               detail::StoredSamples::set_point(*ls, idx, x, y);
                           else if (auto* ss = dynamic_cast<ScatterSeries*>(&series))
                               detail::StoredSamples::set_point(*ss, idx, x, y);
                       });
        return {};
    };
    draw_grid({series, static_cast<int>(count), 2, text, store}, names, series_idx, table_h);
}

// ────────────────────────────────────────────────────────────────────────────
// 3D Data Table (X, Y, Z columns)
// ────────────────────────────────────────────────────────────────────────────

void DataEditor::draw_data_table_3d(Series&         series,
                                    const AxesBase& axes,
                                    int             series_idx,
                                    float           table_h)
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
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 40.0f * overlay_scale());
            ImGui::TableSetupColumn("Row",
                                    ImGuiTableColumnFlags_WidthFixed,
                                    40.0f * overlay_scale());
            ImGui::TableSetupColumn("Col",
                                    ImGuiTableColumnFlags_WidthFixed,
                                    40.0f * overlay_scale());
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
        draw_no_table(series);
        return;
    }

    size_t count = std::min({x_data.size(), y_data.size(), z_data.size()});
    if (count == 0)
    {
        ImGui::TextDisabled("Empty series");
        return;
    }

    const auto column = [&](int col) -> const SampleChunk&
    { return col == 0 ? x_data : (col == 1 ? y_data : z_data); };
    const auto text = [&](int row, int col)
    {
        const SampleChunk& c = column(col);
        return format_sample(c[static_cast<size_t>(row)], 0.0, c.doubles().empty());
    };
    const auto store = [&](int row, int col, double value) -> std::string
    {
        if (column(col).doubles().empty() && std::isinf(static_cast<float>(value)))
            return std::format("{} is too large", typed());
        const size_t idx = static_cast<size_t>(row);
        if (same_value(value, column(col)[idx]))
            return {};
        const auto apply = [idx, col, value](auto& points)
        {
            if (col == 0)
                points.set_point_x(idx, value);
            else if (col == 1)
                points.set_point_y(idx, value);
            else
                points.set_point_z(idx, value);
        };
        commit_samples(series,
                       idx,
                       std::format("Edit {}[{}]", "XYZ"[col], row),
                       [&]
                       {
                           if (auto* ls = dynamic_cast<LineSeries3D*>(&series))
                               apply(*ls);
                           else if (auto* ss = dynamic_cast<ScatterSeries3D*>(&series))
                               apply(*ss);
                       });
        return {};
    };
    const auto* host    = dynamic_cast<const Axes3D*>(&axes);
    const auto  name_of = [](const std::string& label, const char* other)
    { return label.empty() ? std::string(other) : visual_order(label); };
    draw_grid({series, static_cast<int>(count), 3, text, store},
              {host ? name_of(host->xlabel(), "X") : "X",
               host ? name_of(host->ylabel(), "Y") : "Y",
               host ? name_of(host->zlabel(), "Z") : "Z"},
              series_idx,
              table_h);
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
