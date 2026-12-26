#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/table_panel.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <cstring>
    #include <format>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <string_view>
    #include <utility>

    #include "core/bidi.hpp"
    #include "core/data_binding.hpp"
    #include "ui/data/csv_loader.hpp"
    #include "ui/data/csv_plot.hpp"
    #include "ui/data_sidebar/builtin_providers.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/time_cursors.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

using data_sidebar::CsvProvider;

constexpr double FILTER_PAUSE = 0.3;   // s without a key, then the filter is applied
constexpr float  WHEEL_ROWS   = 3.0f;
constexpr char   CELLS_MENU[] = "##cells_menu";

// "1,234,567"
std::string grouped(std::size_t n)
{
    std::string s = std::to_string(n);
    for (std::size_t i = s.size(); i > 3;)
        s.insert(i -= 3, 1, ',');
    return s;
}

std::string counted(std::size_t n, const char* one, const char* many)
{
    return grouped(n) + " " + (n == 1 ? one : many);
}

// Null when it is not open.
const CsvProvider::File* file_in(const CsvProvider& files,
                                 const std::string& path,
                                 const std::string& table)
{
    const auto at =
        std::ranges::find_if(files.files(),
                             [&](const CsvProvider::File& f)
                             { return f.path == path && f.data->options.table == table; });
    return at == files.files().end() ? nullptr : &*at;
}

// The plot in @p figure whose x is that of the rows of this file.
const Axes* plot_of_file(const Figure& figure, const CsvProvider::File& file)
{
    const std::string x_name =
        file.x_col >= 0 && static_cast<std::size_t>(file.x_col) < file.data->headers.size()
            ? file.data->headers[static_cast<std::size_t>(file.x_col)]
            : std::string();
    const Axes* found = nullptr;
    figure.for_each_axes(
        [&](const AxesBase* base)
        {
            const auto* axes = dynamic_cast<const Axes*>(base);
            if (found || !axes)
                return;
            for (const auto& series : axes->series())
            {
                const auto from = series && !series->data_binding().empty()
                                      ? parse_data_binding(series->data_binding())
                                      : std::nullopt;
                if (from && from->scheme == BindingScheme::Csv && from->x_formula.empty()
                    && from->x_field == x_name && same_csv_source(from->source, file.path))
                {
                    found = axes->is_twin() ? axes->twin_host() : axes;
                    return;
                }
            }
        });
    return found;
}

void muted_text(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().text_secondary));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

}   // namespace

TablePanel::TablePanel()
{
    // Frames keep coming while it works (wants_frame()): nobody has to be woken.
    table_.set_background([] {});
}

// ─── Selection ──────────────────────────────────────────────────────────────

std::optional<std::size_t> TablePanel::shown_index(std::uint64_t column) const
{
    const auto& columns = table_.columns();
    for (std::size_t i = 0; i < shown_.size(); ++i)
        if (shown_[i] < columns.size() && columns[shown_[i]].key == column)
            return i;
    return std::nullopt;
}

std::optional<TablePanel::Cell> TablePanel::cell_at(std::size_t row, std::size_t shown) const
{
    if (row >= table_.rows() || shown >= shown_.size())
        return std::nullopt;
    return Cell{row, table_.id_of(row), table_.columns()[shown_[shown]].key};
}

std::optional<CellRange> TablePanel::selection() const
{
    if (!anchor_ || !at_)
        return std::nullopt;
    const auto a = shown_index(anchor_->column);
    const auto b = shown_index(at_->column);
    if (!a || !b)
        return std::nullopt;
    CellRange range;
    range.first_row = std::min(anchor_->row, at_->row);
    range.last_row  = std::max(anchor_->row, at_->row);
    for (std::size_t i = std::min(*a, *b); i <= std::max(*a, *b); ++i)
        range.columns.push_back(shown_[i]);
    return range;
}

TablePanel::Place TablePanel::place_of(double x) const
{
    Place place;
    place.x    = x;
    place.axes = table_.axes() ? table_.axes() : file_axes_.get();
    if (table_.axes())
        for (const TableColumn& c : table_.columns())
            if (c.series && c.key == table_.row_curve())
                place.series = c.series;
    return place;
}

std::optional<TablePanel::Place> TablePanel::marked() const
{
    return visible_ && drawn_ && marked_ && marked_->axes ? marked_ : std::nullopt;
}

void TablePanel::choose(Cell cell, bool extend, Output& out)
{
    at_ = cell;
    if (extend && anchor_)
        return;
    anchor_ = cell;
    if (Place place = place_of(table_.x_of(cell.row)); place.axes && std::isfinite(place.x))
        out.chosen = place;
}

void TablePanel::reveal_row(std::size_t row, bool center)
{
    if (row >= top_ && row < top_ + full_)
        return;
    if (center)
        top_ = row - std::min(row, full_ / 2);
    else
        top_ = row < top_ ? row : row + 1 - full_;
}

// Called in the table.
void TablePanel::reveal_column(std::uint64_t column) const
{
    const auto shown = shown_index(column);
    if (!shown || *shown == 0)
        return;
    const ImGuiTable*       table = ImGui::GetCurrentTable();
    const ImGuiTableColumn& c     = table->Columns[static_cast<int>(shown_[*shown])];
    const float             left  = table->Columns[0].MaxX;
    const float             right = table->InnerClipRect.Max.x;
    const float             now   = ImGui::GetScrollX();
    if (c.MinX < left)
        ImGui::SetScrollX(std::max(0.0f, now - (left - c.MinX)));
    else if (c.MaxX > right)
        ImGui::SetScrollX(now + std::min(c.MaxX - right, c.MinX - left));
}

// The rows can have changed since the last frame: older samples are gone, or the table
// was sorted or filtered.
void TablePanel::follow_order()
{
    const bool reordered = order_seen_ != table_.order_version();
    order_seen_          = table_.order_version();
    const auto find      = [&](std::optional<Cell>& cell)
    {
        if (!cell || (cell->row < table_.rows() && table_.id_of(cell->row) == cell->id))
            return;
        const auto row = table_.row_of(cell->id);
        if (row)
            cell->row = *row;
        else
            cell.reset();
    };
    find(at_);
    // What was a block is spread over the table now.
    if (reordered && at_)
        anchor_ = at_;
    else
        find(anchor_);
    if (!at_ || !anchor_)
    {
        at_ = anchor_ = std::nullopt;
        dragging_     = false;
    }
    if (reordered)
    {
        top_ = 0;
        // Back in the order of the samples: to what is around the row that was found.
        if (at_ && !table_.sorted_by() && table_.filter().empty())
            reveal_row(at_->row, true);
    }
}

// ─── Tools ──────────────────────────────────────────────────────────────────

void TablePanel::draw_filter(float width)
{
    const auto& columns = table_.columns();
    std::string hint    = "value > 0";
    if (columns.size() > 1)
    {
        const TableColumn& c = columns[1];
        hint                 = c.name + " > 0";
        if (c.words)
            hint = c.name + " == \""
                   + (c.words->empty() ? "OK" : table_.text({CellKind::Sample, 0.0, 0.0}, 1)) + '"';
    }
    hint = "Filter, such as " + visual_order(hint);
    ImGui::SetNextItemWidth(width);
    const bool wrong = !table_.filter_error().empty() && !filter_typed_at_;
    if (wrong)
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().error));
    if (ImGui::InputTextWithHint("##filter", hint.c_str(), filter_, sizeof(filter_)))
        filter_typed_at_ = ImGui::GetTime();
    if (wrong)
        ImGui::PopStyleColor();
    if (filter_typed_at_ && (ImGui::IsItemDeactivated() || filter_[0] == '\0'))
        filter_typed_at_ = -FILTER_PAUSE;   // now
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && !ImGui::IsItemActive())
    {
        if (wrong)
            ImGui::SetTooltip("%s", visual_order(table_.filter_error()).c_str());
        else
        {
            std::string text = "Show only the rows where this is true.\nNames: ";
            std::size_t n    = 0;
            for (const TableColumn& c : columns)
            {
                if (++n > 12)
                {
                    text += ", ...";
                    break;
                }
                text += (n > 1 ? ", " : "") + visual_order(c.name);
            }
            text += "\ni is the number of the sample.";
            ImGui::SetTooltip("%s", text.c_str());
        }
    }
}

void TablePanel::draw_go_to(float width)
{
    const auto&       columns = table_.columns();
    const std::string hint =
        columns.empty() ? "Go to" : "Go to " + visual_order(columns.front().title);
    if (std::exchange(focus_go_to_, false))
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(width);
    const bool failed = go_to_failed_;
    if (failed)
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().error));
    go_to_now_ = ImGui::InputTextWithHint(
        "##go_to",
        hint.c_str(),
        go_to_,
        sizeof(go_to_),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (failed)
        ImGui::PopStyleColor();
    if (ImGui::IsItemEdited())
        go_to_failed_ = false;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && !ImGui::IsItemActive())
    {
        if (failed)
            ImGui::SetTooltip("No row for this");
        else if (!columns.empty() && columns.front().dates)
            ImGui::SetTooltip("A time or a date and time, then Enter: the row nearest to it");
        else
            ImGui::SetTooltip("A value, then Enter: the row nearest to it");
    }
}

void TablePanel::go_to(Output& out)
{
    if (!std::exchange(go_to_now_, false))
        return;
    const auto x    = table_.parse_x(go_to_);
    const auto row  = x ? table_.nearest_row(*x) : std::nullopt;
    const auto cell = row ? cell_at(*row, 0) : std::nullopt;
    go_to_failed_   = !cell;
    if (!cell)
        return;
    choose(*cell, false, out);
    out.show = out.chosen;
    reveal_row(*row, true);
    // Enter took the keyboard out of the field; the arrows go on from this row.
    ImGui::SetWindowFocus();
}

void TablePanel::draw_tools(const Input& in)
{
    const float scale = overlay_scale();
    const float gap   = ImGui::GetStyle().ItemSpacing.x;
    const auto* files = in.files && !in.files->files().empty() ? in.files : nullptr;
    const auto  rows  = table_.row_choices();
    const float room  = ImGui::GetContentRegionAvail().x;
    const float combo = 170.0f * scale;
    const float go    = 150.0f * scale;
    float       used  = go + gap;

    if (files)
    {
        const auto*       shown  = file_in(*files, file_, file_table_);
        const char* const figure = "Figure on screen";
        ImGui::SetNextItemWidth(combo);
        if (ImGui::BeginCombo("##source",
                              shown ? widgets::name_label(files->title(*shown)).c_str() : figure,
                              ImGuiComboFlags_HeightLarge))
        {
            const auto* chosen = shown;
            if (ImGui::Selectable(figure, !shown))
                chosen = nullptr;
            for (const auto& f : files->files())
            {
                ImGui::PushID(static_cast<int>(f.id));
                if (ImGui::Selectable(widgets::name_label(files->title(f)).c_str(), shown == &f))
                    chosen = &f;
                ImGui::PopID();
            }
            if (chosen != shown)
            {
                show_file(chosen ? chosen->path : "", chosen ? chosen->data->options.table : "");
                again_ = true;
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s",
                              file_.empty() ? "What the table shows" : visual_order(file_).c_str());
        ImGui::SameLine();
        used += combo + gap;
    }
    if (!rows.empty())
    {
        const auto  row_key = table_.row_curve();
        std::string chosen;
        for (const std::size_t c : rows)
            if (table_.columns()[c].key == row_key)
                chosen = "Rows: " + widgets::name_label(table_.columns()[c].title);
        ImGui::SetNextItemWidth(combo);
        if (ImGui::BeginCombo("##rows", chosen.c_str(), ImGuiComboFlags_HeightLarge))
        {
            for (const std::size_t c : rows)
            {
                const TableColumn& column = table_.columns()[c];
                ImGui::PushID(static_cast<int>(c));
                if (ImGui::Selectable(widgets::name_label(column.title).c_str(),
                                      column.key == row_key))
                {
                    table_.set_row_curve(column.key);
                    again_ = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("One row for each sample of this signal.\n"
                              "The others are read at the time of the row.");
        ImGui::SameLine();
        used += combo + gap;
    }
    // The filter takes the rest, in a line of its own when that is little.
    const float rest = room - used;
    if (rest >= 180.0f * scale)
    {
        draw_filter(rest);
        ImGui::SameLine();
        draw_go_to(go);
    }
    else
    {
        draw_go_to(go);
        draw_filter(-FLT_MIN);
    }
}

// ─── Cells ──────────────────────────────────────────────────────────────────

float TablePanel::usual_width(std::size_t column) const
{
    const float scale = overlay_scale();
    // The colour, the title and the sort arrow.
    float width =
        ImGui::CalcTextSize(table_.heading(column).c_str()).x + 2.0f * ImGui::GetFontSize();
    const std::size_t rows = table_.rows();
    if (const auto* words = table_.columns()[column].words)
        for (std::size_t i = 0; i < std::min<std::size_t>(words->size(), 100); ++i)
        {
            const auto        index = static_cast<double>(i);
            const std::string word  = table_.text({CellKind::Sample, index, index}, column);
            width                   = std::max(width, ImGui::CalcTextSize(word.c_str()).x);
        }
    else if (rows > 0)
        for (std::size_t i = 0; i < 6; ++i)
        {
            const std::size_t row =
                i < 3 ? std::min(i, rows - 1) : rows - 1 - std::min(rows - 1, i - 3);
            width = std::max(width, ImGui::CalcTextSize(table_.text(row, column).c_str()).x);
        }
    return std::clamp(width + ImGui::GetFontSize(), 70.0f * scale, 240.0f * scale);
}

void TablePanel::remember_looks()
{
    const ImGuiTable* table = ImGui::GetCurrentTable();
    if (!table || table->ColumnsCount != static_cast<int>(keys_.size()))
        return;
    // Of curves that are gone, too: undo brings them back.
    if (looks_.size() > 4 * DataTable::MAX_COLUMNS)
        looks_.clear();
    for (int i = 0; i < table->ColumnsCount; ++i)
    {
        const ImGuiTableColumn& c    = table->Columns[i];
        Look&                   look = looks_[keys_[static_cast<std::size_t>(i)]];
        if (c.WidthRequest > 0.0f)
            look.width = c.WidthRequest;
        look.hidden = !c.IsUserEnabled;
        look.order  = static_cast<std::size_t>(c.DisplayOrder);
    }
}

void TablePanel::draw_headers()
{
    const auto& columns = table_.columns();
    ImGuiTable* table   = ImGui::GetCurrentTable();
    const bool  fresh   = table->IsInitializing;
    const auto& sorted  = table_.sorted_by();
    ImGui::TableSetupScrollFreeze(1, 0);
    std::vector<std::string> labels;
    labels.reserve(columns.size());
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        const TableColumn&    column = columns[i];
        ImGuiTableColumnFlags flags  = ImGuiTableColumnFlags_WidthFixed;
        float                 width  = 0.0f;
        if (i == 0)
            flags |= ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_NoReorder;
        if (fresh)
        {
            const auto look = looks_.find(column.key);
            width           = look != looks_.end() && look->second.width > 0.0f ? look->second.width
                                                                                : usual_width(i);
            if (look != looks_.end() && look->second.hidden && i > 0)
                flags |= ImGuiTableColumnFlags_DefaultHide;
            if (sorted && sorted->key == column.key)
                flags |= ImGuiTableColumnFlags_DefaultSort
                         | (sorted->descending ? ImGuiTableColumnFlags_PreferSortDescending : 0);
        }
        labels.push_back(widgets::name_label(table_.heading(i)));
        ImGui::TableSetupColumn(labels.back().c_str(), flags, width);
    }
    if (fresh)
    {
        // The order from before; columns that are new go to the end.
        std::vector<std::size_t> order;
        for (std::size_t i = 1; i < columns.size(); ++i)
            order.push_back(i);
        const auto place = [&](std::size_t i)
        {
            const auto look = looks_.find(columns[i].key);
            return look != looks_.end() ? look->second.order : looks_.size() + columns.size();
        };
        std::ranges::stable_sort(order, {}, place);
        for (std::size_t i = 0; i < order.size(); ++i)
            ImGui::TableSetColumnDisplayOrder(table,
                                              static_cast<int>(order[i]),
                                              static_cast<int>(i + 1));
    }

    const float height = ImGui::TableGetHeaderRowHeight();
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers, height);
    const float dot = ImGui::GetFontSize() * 0.5f;
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (!ImGui::TableSetColumnIndex(static_cast<int>(i)))
            continue;
        const TableColumn& column = columns[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (column.color)
            ImGui::SetCursorScreenPos(ImVec2(at.x + dot * 1.6f, at.y));
        ImGui::TableHeader(labels[i].c_str());
        if (column.color)
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(at.x + dot * 0.6f, at.y + ImGui::GetTextLineHeight() * 0.5f),
                dot * 0.6f,
                ImGui::GetColorU32(
                    ImVec4(column.color->r, column.color->g, column.color->b, 1.0f)));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        {
            std::string text = visual_order(column.title);
            if (!column.where.empty())
                text += "\nIn " + visual_order(column.where);
            if (column.right_axis)
                text += "\nOn the right axis";
            if (column.name != column.title)
                text += "\nIn a filter: " + visual_order(column.name);
            ImGui::SetTooltip("%s", text.c_str());
        }
        ImGui::PopID();
    }
}

void TablePanel::use_mouse(float top, float bottom, Output& out)
{
    ImGuiTable*       table = ImGui::GetCurrentTable();
    const ImGuiIO&    io    = ImGui::GetIO();
    const std::size_t rows  = table_.rows();
    const float       row_h = ImGui::GetTextLineHeight() + 2.0f * ImGui::GetStyle().CellPadding.y;
    const ImRect      body(table->InnerClipRect.Min.x, top, table->InnerClipRect.Max.x, bottom);
    const ImGuiID     id = ImGui::GetID("##cells");

    // One item for all cells: it keeps the mouse when a drag leaves them.
    ImGui::TablePushBackgroundChannel();
    bool hovered = false;
    bool held    = false;
    bool pressed = false;
    if (ImGui::ItemAdd(body, id, nullptr, ImGuiItemFlags_NoNav))
        pressed = ImGui::ButtonBehavior(body,
                                        id,
                                        &hovered,
                                        &held,
                                        ImGuiButtonFlags_MouseButtonLeft
                                            | ImGuiButtonFlags_MouseButtonRight
                                            | ImGuiButtonFlags_PressedOnClick);
    const bool tooltip = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);
    ImGui::TablePopBackgroundChannel();
    dragging_ = dragging_ && held;

    // The column under the mouse, or the nearest one.
    std::size_t shown = 0;
    for (std::size_t i = 0; i < shown_.size(); ++i)
    {
        const ImGuiTableColumn& c = table->Columns[static_cast<int>(shown_[i])];
        // The first one stays where it is and lies over those scrolled under it.
        if (i == 0 ? io.MousePos.x < c.MaxX : io.MousePos.x >= c.MinX)
        {
            shown = i;
            if (i == 0)
                break;
        }
    }
    const float line  = std::floor((io.MousePos.y - top) / row_h);
    const auto  below = static_cast<std::size_t>(std::clamp(line, 0.0f, static_cast<float>(full_)));
    const std::size_t row = std::min(top_ + below, rows - 1);

    if (hovered && io.MouseWheel != 0.0f && !io.KeyCtrl && !io.KeyShift)
    {
        wheel_ -= io.MouseWheel * WHEEL_ROWS;
        const float whole = std::trunc(wheel_);
        wheel_ -= whole;
        if (whole < 0.0f)
            top_ -= std::min(top_, static_cast<std::size_t>(-whole));
        else
            top_ += static_cast<std::size_t>(whole);
    }

    if (pressed && io.MouseClicked[ImGuiMouseButton_Right])
    {
        // On a cell that is not selected: that one.
        const auto range = selection();
        const bool inside =
            range && row >= range->first_row && row <= range->last_row
            && std::ranges::find(range->columns, shown_[shown]) != range->columns.end();
        if (!inside)
            if (const auto cell = cell_at(row, shown))
                choose(*cell, false, out);
        open_menu_ = true;
    }
    else if (pressed && io.MouseClicked[ImGuiMouseButton_Left])
    {
        if (const auto cell = cell_at(row, shown))
        {
            const bool twice = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            choose(*cell, io.KeyShift, out);
            if (twice)
                out.show = out.chosen;
            dragging_ = !twice;
        }
    }
    else if (dragging_)
    {
        // Past the edge the rows move, faster further out.
        const float past = io.MousePos.y < top      ? io.MousePos.y - top
                           : io.MousePos.y > bottom ? io.MousePos.y - bottom
                                                    : 0.0f;
        drag_rows_ += past / row_h * 12.0f * io.DeltaTime;
        const float whole = std::trunc(drag_rows_);
        drag_rows_        = past == 0.0f ? 0.0f : drag_rows_ - whole;
        std::size_t to    = row;
        if (whole < 0.0f)
        {
            top_ -= std::min(top_, static_cast<std::size_t>(-whole));
            to = top_;
        }
        else if (whole > 0.0f)
        {
            top_ = std::min(top_ + static_cast<std::size_t>(whole), rows - std::min(rows, full_));
            to   = std::min(top_ + full_ - 1, rows - 1);
        }
        if (const auto cell = cell_at(to, shown))
        {
            if (cell->column != at_->column)
                reveal_column(cell->column);
            at_ = cell;
        }
    }

    if (tooltip && !dragging_ && row == top_ + below)
    {
        const TableCell cell = table_.cell(row, shown_[shown]);
        if (cell.kind == CellKind::Interpolated)
            ImGui::SetTooltip("Read between two samples");
        else if (cell.kind == CellKind::Nearest)
            ImGui::SetTooltip("The nearest sample");
        else if (cell.kind == CellKind::Held)
            ImGui::SetTooltip("Unchanged since the sample before");
    }
}

void TablePanel::use_keys(Output& out)
{
    const ImGuiIO& io    = ImGui::GetIO();
    const auto     press = [](ImGuiKey key) { return ImGui::IsKeyPressed(key); };
    has_keys_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io.WantTextInput
                && !list_had_keys() && ImGui::GetCurrentContext()->OpenPopupStack.empty();
    if (!has_keys_)
        return;
    // The arrows and Enter are for the table now, not for the plot.
    ImGui::SetNextFrameWantCaptureKeyboard(true);
    const std::size_t rows = table_.rows();
    if (rows == 0 || shown_.empty())
        return;

    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
    {
        const auto first = cell_at(0, 0);
        const auto last  = cell_at(rows - 1, shown_.size() - 1);
        anchor_          = first;
        at_              = last;
        return;
    }
    if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_C, false))
    {
        copy(false, out);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && anchor_)
    {
        const bool several = anchor_->id != at_->id || anchor_->column != at_->column;
        anchor_            = several ? anchor_ : std::nullopt;
        at_                = anchor_;
        return;
    }
    const std::size_t page = std::max<std::size_t>(1, full_ > 1 ? full_ - 1 : 1);
    std::size_t       row  = at_ ? at_->row : 0;
    std::size_t       col  = at_ ? shown_index(at_->column).value_or(0) : 0;
    if (press(ImGuiKey_UpArrow))
        row -= std::min<std::size_t>(row, 1);
    else if (press(ImGuiKey_DownArrow))
        row += at_ ? 1 : 0;
    else if (press(ImGuiKey_PageUp))
        row -= std::min(row, page);
    else if (press(ImGuiKey_PageDown))
        row += page;
    else if (press(ImGuiKey_Home))
        row = 0;
    else if (press(ImGuiKey_End))
        row = rows - 1;
    else if (press(ImGuiKey_LeftArrow))
        col -= std::min<std::size_t>(col, 1);
    else if (press(ImGuiKey_RightArrow))
        col += at_ ? 1 : 0;
    else
    {
        if (at_
            && (ImGui::IsKeyPressed(ImGuiKey_Enter, false)
                || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
        {
            choose(*at_, false, out);
            out.show = out.chosen;
        }
        return;
    }
    if (const auto cell = cell_at(std::min(row, rows - 1), std::min(col, shown_.size() - 1)))
    {
        choose(*cell, io.KeyShift, out);
        reveal_row(cell->row);
        reveal_column(cell->column);
    }
}

void TablePanel::draw_rows(std::size_t count, std::optional<std::size_t> crosshair_row)
{
    const auto&       th    = theme();
    ImDrawList*       dl    = ImGui::GetWindowDrawList();
    const float       row_h = ImGui::GetTextLineHeight() + 2.0f * ImGui::GetStyle().CellPadding.y;
    const ImU32       even  = ImGui::GetColorU32(ImGuiCol_TableRowBg);
    const ImU32       odd   = ImGui::GetColorU32(ImGuiCol_TableRowBgAlt);
    const ImU32       selected = to_imu32(th.accent, 0.22f);
    const ImU32       pointed  = to_imu32(th.accent, 0.14f);
    const auto        range    = selection();
    const std::size_t end      = std::min(table_.rows(), top_ + count);
    for (std::size_t row = top_; row < end; ++row)
    {
        if (row != top_)
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_h);
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, row % 2 == 0 ? even : odd);
        if (crosshair_row == row)
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, pointed);
        const bool in_rows = range && row >= range->first_row && row <= range->last_row;
        for (const std::size_t column : shown_)
        {
            if (!ImGui::TableSetColumnIndex(static_cast<int>(column)))
                continue;
            if (in_rows && std::ranges::find(range->columns, column) != range->columns.end())
                ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, selected);
            const TableCell cell  = table_.cell(row, column);
            const bool      words = table_.columns()[column].words != nullptr;
            std::string     text  = table_.text(cell, column);
            if (words)
                text = visual_order(text);
            const bool   exact = cell.kind == CellKind::Sample;
            const ImVec2 pos   = ImGui::GetCursorScreenPos();
            const float  room  = ImGui::GetContentRegionAvail().x;
            const ImVec2 size  = ImGui::CalcTextSize(text.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  to_imvec4(exact ? th.text_primary : th.text_tertiary));
            if (size.x <= room)
                dl->AddText(ImVec2(words ? pos.x : pos.x + room - size.x, pos.y),
                            ImGui::GetColorU32(ImGuiCol_Text),
                            text.c_str());
            else
                ImGui::RenderTextEllipsis(dl,
                                          pos,
                                          ImVec2(pos.x + room, pos.y + size.y),
                                          pos.x + room,
                                          text.data(),
                                          text.data() + text.size(),   // also after "##"
                                          &size);
            ImGui::PopStyleColor();
            if (at_ && at_->row == row && at_->column == table_.columns()[column].key)
            {
                const ImRect r =
                    ImGui::TableGetCellBgRect(ImGui::GetCurrentTable(), static_cast<int>(column));
                dl->AddRect(ImVec2(r.Min.x + 1.0f, r.Min.y),
                            ImVec2(r.Max.x - 1.0f, r.Max.y),
                            to_imu32(th.accent));
            }
        }
    }
}

void TablePanel::draw_cells(const Input& in, float height, Output& out)
{
    const auto&                columns = table_.columns();
    std::vector<std::uint64_t> keys;
    keys.reserve(columns.size());
    for (const TableColumn& c : columns)
        keys.push_back(c.key);
    if (keys != keys_ || source_ != table_.source())
    {
        // Another table of Dear ImGui, which knows its columns by their number.
        if (source_ != table_.source())
        {
            looks_.clear();
            top_    = 0;
            anchor_ = at_ = std::nullopt;
            dragging_     = false;
            at_end_       = false;
        }
        source_ = table_.source();
        keys_   = std::move(keys);
        ++layout_;
    }

    const ImGuiStyle&         style = ImGui::GetStyle();
    const float               bar   = style.ScrollbarSize;
    const ImVec2              at    = ImGui::GetCursorScreenPos();
    const float               width = ImGui::GetContentRegionAvail().x;
    const float               row_h = ImGui::GetTextLineHeight() + 2.0f * style.CellPadding.y;
    const std::size_t         rows  = table_.rows();
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable
                                      | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable
                                      | ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate
                                      | ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingFixedFit
                                      | ImGuiTableFlags_NoSavedSettings;
    float body_top    = at.y;
    float body_bottom = at.y + height;
    if (ImGui::BeginTable(std::format("##cells{}", layout_).c_str(),
                          static_cast<int>(columns.size()),
                          FLAGS,
                          ImVec2(std::max(1.0f, width - bar), height)))
    {
        ImGuiTable*  table = ImGui::GetCurrentTable();
        ImGuiWindow* inner = table->InnerWindow;
        draw_headers();
        remember_looks();
        shown_.clear();
        for (int i = 0; i < table->ColumnsCount; ++i)
            if (const int c = table->DisplayOrderToIndex[i]; table->Columns[c].IsEnabled)
                shown_.push_back(static_cast<std::size_t>(c));

        if (const ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs())
        {
            std::optional<DataTable::Sort> sort;
            if (specs->SpecsCount > 0)
                sort = DataTable::Sort{
                    columns[static_cast<std::size_t>(specs->Specs[0].ColumnIndex)].key,
                    specs->Specs[0].SortDirection == ImGuiSortDirection_Descending};
            again_ = again_ || sort != table_.sorted_by();
            table_.sort_by(sort);
        }

        body_top        = table->RowPosY1 + ImGui::TableGetHeaderRowHeight();
        body_bottom     = table->InnerWindow->InnerRect.Max.y;
        const float fit = std::max(1.0f, std::floor((body_bottom - body_top) / row_h));
        full_           = static_cast<std::size_t>(fit);
        const auto last = [&] { return rows - std::min(rows, full_); };
        // New samples below the last row come into view.
        if (at_end_ && rows > rows_)
            top_ = last();
        rows_ = rows;

        std::optional<std::size_t> crosshair_row;
        const Axes*                plot = table_.axes() ? table_.axes() : file_axes_.get();
        if (plot && in.crosshair_axes && cursors::same_x(*plot, *in.crosshair_axes, in.links))
        {
            crosshair_row = table_.row_at(in.crosshair_x);
            if (crosshair_row && in.crosshair_x != crosshair_x_)
                reveal_row(*crosshair_row, true);
            crosshair_x_ = in.crosshair_x;
        }

        if (rows > 0 && !shown_.empty())
        {
            // In the first row, which draw_rows() goes on with.
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_h);
            ImGui::TableSetColumnIndex(static_cast<int>(shown_.front()));
            use_mouse(body_top, body_bottom, out);
        }
        go_to(out);
        use_keys(out);
        top_    = std::min(top_, last());
        at_end_ = rows > full_ && top_ == last();
        draw_rows(full_ + 1, crosshair_row);
        ImGui::EndTable();
        // The last row is often cut off: no scrollbar of the table itself for that.
        inner->DC.CursorMaxPos.y = std::min(inner->DC.CursorMaxPos.y, inner->InnerRect.Min.y);
    }

    // In rows, not in pixels: a float cannot count those of a long table.
    const float  table_bottom = at.y + height;
    const ImRect bar_rect(at.x + width - bar, body_top, at.x + width, table_bottom);
    if (rows > full_)
    {
        ImS64 scroll = static_cast<ImS64>(top_);
        ImGui::ScrollbarEx(bar_rect,
                           ImGui::GetID("##rows_scroll"),
                           ImGuiAxis_Y,
                           &scroll,
                           static_cast<ImS64>(full_),
                           static_cast<ImS64>(rows));
        top_ = static_cast<std::size_t>(std::max<ImS64>(0, scroll));
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, table_bottom + style.ItemSpacing.y));
}

void TablePanel::copy(bool header, Output& out)
{
    const auto range = selection();
    if (!range)
        return;
    const auto text = table_.tsv(*range, header, MAX_COPY);
    out.too_much    = !text;
    if (!text)
        return;
    ImGui::SetClipboardText(text->c_str());
    out.copied = (range->last_row - range->first_row + 1) * range->columns.size();
}

void TablePanel::draw_menu(Output& out)
{
    if (std::exchange(open_menu_, false))
        ImGui::OpenPopup(CELLS_MENU);
    if (!ImGui::BeginPopup(CELLS_MENU))
        return;
    if (ImGui::MenuItem("Copy", "Ctrl+C", false, anchor_.has_value()))
        copy(false, out);
    if (ImGui::MenuItem("Copy with Header", nullptr, false, anchor_.has_value()))
        copy(true, out);
    ImGui::Separator();
    if (ImGui::MenuItem("Select All", "Ctrl+A", false, table_.rows() > 0 && !shown_.empty()))
    {
        anchor_ = cell_at(0, 0);
        at_     = cell_at(table_.rows() - 1, shown_.size() - 1);
    }
    ImGui::EndPopup();
}

void TablePanel::draw_status()
{
    const auto& th    = theme();
    const float gap   = 18.0f * overlay_scale();
    const auto  piece = [&](const std::string& text, const Color& color, const char* tip = nullptr)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(color));
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s", tip);
        ImGui::SameLine(0.0f, gap);
    };
    summary_open_ = false;

    const bool filtered = !table_.filter().empty() && table_.filter_error().empty();
    if (table_.working())
        piece(std::format("{} {:.0f} %",
                          filtered && !table_.sorted_by() ? "Filtering..." : "Sorting...",
                          100.0 * table_.progress()),
              th.text_secondary);
    else if (!table_.filter_error().empty())
    {
        // Instead of the rest: there is no room for both.
        const std::string error = visual_order(table_.filter_error());
        piece(error, th.error, error.c_str());
        ImGui::NewLine();
        return;
    }
    else
        piece(filtered ? grouped(table_.rows()) + " of " + counted(table_.all_rows(), "row", "rows")
                       : counted(table_.rows(), "row", "rows"),
              th.text_secondary);

    const auto range = selection();
    if (range && (range->first_row != range->last_row || range->columns.size() > 1))
    {
        const CellSummary& of = table_.summarize(*range);
        summary_open_         = !of.complete();
        if (!of.complete())
            piece(std::format("Reading the cells... {:.0f} %", 100.0 * of.done), th.text_secondary);
        else if (of.count == 0)
            piece("No numbers selected", th.text_secondary);
        else
        {
            const TableColumn* column =
                of.columns.size() == 1 ? &table_.columns()[of.columns.front()] : nullptr;
            const auto value = [&](double v)
            {
                if (!column)
                    return std::format("{:.10g}", v);
                return table_.text({CellKind::Sample, v, v - column->y_offset}, of.columns.front());
            };
            piece("Count " + grouped(of.count), th.text_primary);
            // Neither means anything for dates.
            if (!column || !column->dates)
            {
                piece(std::format("Sum {:.10g}", of.sum), th.text_primary);
                piece(std::format("Mean {:.10g}", of.mean()), th.text_primary);
            }
            piece("Min " + value(of.min), th.text_primary);
            piece("Max " + value(of.max), th.text_primary);
        }
    }
    else
    {
        const auto& columns = table_.columns();
        if (std::ranges::any_of(columns, [](const TableColumn& c) { return !c.same_x; }))
            piece("Grey: between samples",
                  th.text_tertiary,
                  "These signals have no sample at the time of the row.\nThe value is read as the "
                  "cursors read it.");
        if (table_.other_x() > 0)
            piece(counted(table_.other_x(), "signal", "signals") + " with another x axis not shown",
                  th.text_tertiary);
        if (table_.texts() > 0)
            piece(counted(table_.texts(), "text column", "text columns") + " not shown",
                  th.text_tertiary);
        if (table_.too_many() > 0)
            piece(counted(table_.too_many(), "more column", "more columns") + " not shown",
                  th.text_tertiary);
    }
    ImGui::NewLine();
}

// ─── The panel ──────────────────────────────────────────────────────────────

bool TablePanel::wants_frame() const
{
    return visible_
           && (focus_go_to_
               || (drawn_
                   && (again_ || filter_typed_at_ || summary_open_ || dragging_ || table_.working()
                       || table_.wants_frame())));
}

TablePanel::Output TablePanel::draw(const Input& in)
{
    Output out;
    drawn_    = false;
    has_keys_ = false;
    // The plots draw it before the panel does: in the next frame.
    const std::optional<double> mark = marked_ ? std::optional(marked_->x) : std::nullopt;
    marked_.reset();
    again_ = false;
    if (!visible_)
        return out;

    // Not when the window is docked, or the shell docks it now: a position would undock it.
    const ImGuiWindow* window = ImGui::FindWindowByName(TITLE);
    const bool         docked =
        (window && window->DockId != 0)
        || (ImGui::GetCurrentContext()->NextWindowData.HasFlags & ImGuiNextWindowDataFlags_HasDock);
    if (!docked)
    {
        ImGui::SetNextWindowPos(shell::floating_panel_pos(0), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(760.0f * overlay_scale(), 360.0f * overlay_scale()),
                                 ImGuiCond_FirstUseEver);
    }
    if (focus_go_to_)
    {
        ImGui::SetNextWindowFocus();   // it can be behind another tab
        ImGui::SetNextWindowCollapsed(false);
    }
    if (!ImGui::Begin(TITLE,
                      &visible_,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        ImGui::End();
        return out;
    }
    drawn_ = true;

    const CsvProvider::File* file = in.files ? file_in(*in.files, file_, file_table_) : nullptr;
    if (!file)
        file_.clear();   // closed
    file_axes_ = nullptr;
    if (filter_typed_at_ && ImGui::GetTime() - *filter_typed_at_ >= FILTER_PAUSE)
    {
        filter_typed_at_.reset();
        table_.set_filter(filter_);
    }
    if (file)
    {
        table_.show_file(file->data, file->x_col, in.files->is_followed(file->id));
        if (in.figure)
            file_axes_ = plot_of_file(*in.figure, *file);
    }
    else
    {
        table_.show_figure(in.figure, in.links, in.mode);
    }

    draw_tools(in);
    if (table_.columns().empty())
    {
        // The figure can close during a drag.
        dragging_     = false;
        summary_open_ = false;
        muted_text("Plot a line or a scatter to see its samples here. A CSV file that is open in "
                   "the Data panel can be shown without a plot.");
        ImGui::End();
        return out;
    }
    follow_order();
    const ImVec2 cell   = ImGui::GetStyle().CellPadding;
    const float  line   = ImGui::GetTextLineHeight();
    const float  room   = ImGui::GetContentRegionAvail().y;
    const float  status = line + ImGui::GetStyle().ItemSpacing.y;
    // In a low panel the rows come before the line below them.
    const bool with_status = room - status >= 5.0f * line;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(cell.x, std::floor(cell.y * 0.5f)));
    draw_cells(in, std::max(with_status ? room - status : room, 3.0f * line), out);
    ImGui::PopStyleVar();
    draw_menu(out);
    summary_open_ = false;
    if (with_status)
        draw_status();
    else
        ImGui::Dummy({});   // the cursor is below the table: it counts as its end
    if (anchor_ && anchor_->row < table_.rows())
        if (const Place place = place_of(table_.x_of(anchor_->row));
            place.axes && std::isfinite(place.x))
            marked_ = place;
    again_ = again_ || mark != (marked_ ? std::optional(marked_->x) : std::nullopt);
    ImGui::End();
    return out;
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
