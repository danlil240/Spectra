// data_sidebar.cpp — docked Data sidebar (ImGui view over DataSidebarModel).

#include "ui/data_sidebar/data_sidebar.hpp"
#include "core/bidi.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include <spectra/color.hpp>
#include <spectra/series.hpp>

#include "core/label_layout.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data_sidebar/builtin_providers.hpp"
#include "ui/layout/layout_manager.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/imgui/popup_keys.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::ui::data_sidebar
{

std::vector<RowMenuItem> row_menu_items(const RowMenuState& s)
{
    std::vector<RowMenuItem> items;
    if (s.source_row && s.state == DataSource::State::Stopped)
        items.push_back(RowMenuItem::Start);
    if (s.source_row && s.state == DataSource::State::NotLoaded)
        items.push_back(RowMenuItem::Load);
    if (s.source_row && s.state == DataSource::State::Running)
        items.push_back(RowMenuItem::Stop);
    if (s.can_expand)
        items.push_back(RowMenuItem::ExpandOrCollapse);
    if (s.provider_actions && s.has_open)
        items.push_back(RowMenuItem::Open);
    if (s.provider_actions && s.has_details)
        items.push_back(RowMenuItem::Details);
    if (s.source_row && s.can_show_table && s.state != DataSource::State::NotLoaded)
        items.push_back(RowMenuItem::Table);
    if (s.source_row && s.can_follow)
        items.push_back(RowMenuItem::Follow);
    if (s.source_row && s.can_reload)
        items.push_back(RowMenuItem::Reload);
    if (s.source_row && s.can_replace)
        items.push_back(RowMenuItem::Replace);
    if (s.source_row && s.can_add_to_plots)
        items.push_back(RowMenuItem::AddToPlots);
    if (s.source_row && s.can_shift)
        items.push_back(RowMenuItem::Shift);
    if (s.source_row && s.can_close)
    {
        if (!items.empty())
            items.push_back(RowMenuItem::Separator);
        items.push_back(RowMenuItem::Close);
    }
    return items;
}

void DataSidebar::set_undo_manager(UndoManager* undo)
{
    undo_ = undo;
    if (undo)
        model_.set_undo_group(
            [undo](const std::string& label, const std::function<void()>& change)
            {
                undo->begin_group(label);
                change();
                undo->end_group();
            });
    else
        model_.set_undo_group({});
}

std::vector<std::string> DataSidebar::files() const
{
    std::vector<std::string> out;
    for (size_t i = 0; i < model_.provider_count(); ++i)
        model_.provider(i)->list_files(out);
    return out;
}

void DataSidebar::add_unloaded_files(const std::vector<std::string>& paths)
{
    for (const std::string& path : paths)
        for (size_t i = 0; i < model_.provider_count(); ++i)
            if (model_.provider(i)->add_unloaded(path))
                break;
}

void DataSidebar::replace_csv_file(const std::string&             from,
                                   const std::string&             to,
                                   std::shared_ptr<const CsvData> data,
                                   bool                           keep)
{
    if (!csv_)
        return;
    // The table that was read like this one, else any of the file.
    const uint64_t same     = data ? csv_->file_id(from, &data->options.table) : 0;
    const uint64_t old_id   = same != 0 ? same : csv_->file_id(from);
    const bool     was_open = csv_->file_id(to) != 0;
    const uint64_t new_id   = csv_->add_file_like(old_id, to, std::move(data));
    // Curves that it had before may still be of an earlier version.
    if (!was_open || new_id == old_id)
        csv_->curves_reloaded(to);
    last_refresh_time_ = -1.0;
    if (new_id == 0 || new_id == old_id)
        return;
    // One that the workspace lists without having read it has no id.
    const bool listed = !keep && (old_id != 0 ? csv_->close_source(old_id) : csv_->forget(from));
    model_.refresh();
    if (!undo_)
        return;
    UndoAction action;
    action.description = "Replace file";
    action.owner       = &UI_STATE_OWNER;
    action.undo_fn     = [this, csv = csv_, from, old_id, new_id, listed, was_open]()
    {
        if (listed && !(old_id != 0 && csv->reopen_source(old_id)))
            csv->add_unloaded(from);
        if (!was_open)
            csv->close_source(new_id);
        model_.refresh();
    };
    action.redo_fn = [this, csv = csv_, from, old_id, new_id, listed, was_open]()
    {
        if (!was_open)
            csv->reopen_source(new_id);
        if (listed && !(old_id != 0 && csv->close_source(old_id)))
            csv->forget(from);
        model_.refresh();
    };
    undo_->push(std::move(action));
}

bool DataSidebar::close_source_row(size_t row)
{
    const auto& rows = model_.rows();
    if (row >= rows.size() || rows[row].kind != RowKind::Source)
        return false;
    const DataRow r    = rows[row];
    DataProvider* prov = model_.provider(r.provider);
    if (!prov || !prov->supports_close())
        return false;
    const DataSource& src  = model_.sources(r.provider)[r.source];
    const uint64_t    key  = src.key;
    const std::string name = src.name;
    const bool        read = src.state != DataSource::State::NotLoaded;
    if (!prov->close_source(key))
        return false;
    model_.refresh();
    // A file can be brought back (Ctrl+Z); the series plotted from it were never touched.
    if (read && undo_ && prov->supports_reopen())
    {
        UndoAction action;
        action.description = "Close " + name;
        action.undo_fn     = [this, prov, key, name]()
        {
            if (prov->reopen_source(key))
                model_.set_status("Reopened " + name, false);
            model_.refresh();
        };
        action.redo_fn = [this, prov, key, name]()
        {
            if (prov->close_source(key))
                model_.set_status("Closed " + name, false);
            model_.refresh();
        };
        undo_->push(std::move(action));
        // One short line (the sidebar does not wrap it); the plotted series
        // stay, which the plot shows.
        model_.set_status("Closed " + name + " (Ctrl+Z reopens it)", false);
    }
    else
    {
        model_.set_status("Closed " + name, false);
    }
    return true;
}

#ifndef SPECTRA_USE_IMGUI

void DataSidebar::draw(ImFont*, ImFont*) {}
void DataSidebar::draw_rows(ImFont*) {}
void DataSidebar::draw_selection_menu() {}
void DataSidebar::draw_xy_drag() {}
void DataSidebar::run_pending_actions() {}
void DataSidebar::run_selection_action() {}

#else

namespace
{

// Seconds between provider re-lists while the sidebar is open.
constexpr double REFRESH_INTERVAL_S = 0.5;

bool is_container(RowKind k)
{
    return k == RowKind::Provider || k == RowKind::Source || k == RowKind::Group;
}

// Draw `icon` with the icon font at `size`, vertically centred in a row.
float draw_icon(ImDrawList* dl, Icon icon, float size, ImVec2 pos, float row_h, ImU32 col)
{
    ImFont* font = ui::icon_font(size);
    if (!font)
        return 0.0f;
    const char*  glyph = ui::icon_str(icon);
    const ImVec2 sz    = font->CalcTextSizeA(size, FLT_MAX, 0.0f, glyph);
    dl->AddText(font, size, ImVec2(pos.x, pos.y + std::floor((row_h - sz.y) * 0.5f)), col, glyph);
    return sz.x;
}

std::string signals_text(size_t n)
{
    return std::to_string(n) + (n == 1 ? " Signal" : " Signals");
}

}   // namespace

void DataSidebar::draw(ImFont* heading_font, ImFont* /*icon_font*/)
{
    if (!layout_)
        return;
    const Rect bounds = layout_->left_panel_rect();
    if (bounds.w < 1.0f || bounds.h < 1.0f)
    {
        was_visible_ = false;
        return;
    }
    if (!was_visible_)
    {
        // Just opened: fresh lists, and typing goes straight to the search.
        focus_search_      = true;
        scroll_to_sel_     = true;
        last_refresh_time_ = -1.0;
    }
    was_visible_ = true;

    const double now = ImGui::GetTime();
    if (last_refresh_time_ < 0.0 || now - last_refresh_time_ >= REFRESH_INTERVAL_S)
    {
        model_.refresh();
        last_refresh_time_ = now;
    }

    const auto& th = ui::theme();
    const float s  = ui::overlay_scale();   // the tokens are sizes at 100 %

    // ── Resize grip on the right edge ──
    {
        const float handle_w = LayoutManager::RESIZE_HANDLE_WIDTH * s;
        const float handle_x = bounds.x + bounds.w - handle_w * 0.5f;
        ImGui::SetNextWindowPos(ImVec2(handle_x, bounds.y));
        ImGui::SetNextWindowSize(ImVec2(handle_w, bounds.h));
        const ImGuiWindowFlags handle_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoFocusOnAppearing;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        if (ImGui::Begin("##data_sidebar_resize", nullptr, handle_flags))
        {
            ImGui::SetCursorScreenPos(ImVec2(handle_x, bounds.y));
            ImGui::InvisibleButton("##grip", ImVec2(handle_w, bounds.h));
            const bool hovered = ImGui::IsItemHovered();
            const bool active  = ImGui::IsItemActive();
            if (hovered || active)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                const float x = bounds.x + bounds.w;
                ImGui::GetWindowDrawList()->AddLine(ImVec2(x, bounds.y),
                                                    ImVec2(x, bounds.y + bounds.h),
                                                    ui::to_imu32(th.accent, active ? 1.0f : 0.5f),
                                                    (active ? 3.0f : 2.0f) * s);
            }
            if (active)
                layout_->set_left_panel_width((ImGui::GetIO().MousePos.x - bounds.x) / s);
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                layout_->set_left_panel_width(LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    // ── Panel ──
    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoBackground;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_3 * s, ui::tokens::PANEL_PADDING * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    if (ImGui::Begin("##data_sidebar", nullptr, flags))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // Solid surface (themes without glass draw no backdrop of their own) and
        // a hairline on the canvas side.
        dl->AddRectFilled(ImVec2(bounds.x, bounds.y),
                          ImVec2(bounds.x + bounds.w, bounds.y + bounds.h),
                          ui::to_imu32(th.bg_secondary, 1.0f));
        dl->AddLine(ImVec2(bounds.x + bounds.w - 1.0f, bounds.y),
                    ImVec2(bounds.x + bounds.w - 1.0f, bounds.y + bounds.h),
                    ui::to_imu32(th.border_subtle, 0.6f),
                    1.0f);

        // ── Eyebrow header + close ──
        {
            if (heading_font)
                ImGui::PushFont(heading_font);
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(th.text_tertiary));
            ImGui::TextUnformatted("DATA");
            ImGui::PopStyleColor();
            if (heading_font)
                ImGui::PopFont();

            const float  btn = ImGui::GetTextLineHeight();
            const ImVec2 cur = ImGui::GetItemRectMin();
            ImGui::SameLine();
            ImGui::SetCursorScreenPos(
                ImVec2(bounds.x + bounds.w - ui::tokens::SPACE_3 * s - btn, cur.y));
            const bool clicked = ImGui::InvisibleButton("##close", ImVec2(btn, btn));
            const bool hovered = ImGui::IsItemHovered();
            draw_icon(dl,
                      Icon::Close,
                      ui::tokens::ICON_XS * s,
                      ImVec2(ImGui::GetItemRectMin().x + 2.0f * s, ImGui::GetItemRectMin().y),
                      btn,
                      ui::to_imu32(hovered ? th.text_primary : th.text_tertiary));
            if (hovered)
                ImGui::SetTooltip("Close the Data Sidebar");
            if (clicked)
                layout_->set_left_panel_visible(false);
            ImGui::Dummy(ImVec2(0.0f, ui::tokens::SPACE_1 * s));
        }

        // ── Search ──
        bool search_active = false;
        {
            if (focus_search_)
            {
                ImGui::SetKeyboardFocusHere();
                focus_search_ = false;
            }
            const bool  has_query = search_buf_[0] != '\0';
            const float clear_w =
                has_query ? (ImGui::GetFrameHeight() + ui::tokens::SPACE_1 * s) : 0.0f;
            ImGui::SetNextItemWidth(has_query ? -clear_w : -FLT_MIN);
            if (ImGui::InputTextWithHint("##data_search",
                                         "Search sources and fields",
                                         search_buf_,
                                         sizeof(search_buf_),
                                         ImGuiInputTextFlags_EscapeClearsAll))
            {
                model_.set_query(search_buf_);
                scroll_to_sel_ = true;
            }
            search_active = ImGui::IsItemActive();
            if (has_query)
            {
                ImGui::SameLine(0.0f, ui::tokens::SPACE_1 * s);
                if (ImGui::Button("x##clear_data_search", ImVec2(ImGui::GetFrameHeight(), 0.0f)))
                {
                    search_buf_[0] = '\0';
                    model_.set_query("");
                    scroll_to_sel_ = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Clear search");
            }
        }

        // ── Summary + status ──
        {
            char summary[128];
            if (model_.filtering())
                std::snprintf(summary,
                              sizeof(summary),
                              "%zu %s",
                              model_.match_count(),
                              model_.match_count() == 1 ? "match" : "matches");
            else
                std::snprintf(summary,
                              sizeof(summary),
                              "%zu %s in %zu %s",
                              model_.field_count(),
                              model_.field_count() == 1 ? "field" : "fields",
                              model_.source_count(),
                              model_.source_count() == 1 ? "source" : "sources");
            if (const size_t n = model_.selected_field_count(); n > 1)
            {
                const size_t len = std::strlen(summary);
                std::snprintf(summary + len, sizeof(summary) - len, ", %zu selected", n);
            }
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ui::to_imvec4(model_.filtering() && model_.match_count() == 0 ? th.warning
                                                                              : th.text_secondary));
            ImGui::TextUnformatted(summary);
            ImGui::PopStyleColor();

            // The status ("Plotted x (N rows)") has its own line, always
            // there, so the rows below do not jump when it appears; a long
            // message is cut and shown whole on hover.  It fades out after a
            // few seconds (status_alpha).
            const float  line_h = ImGui::GetTextLineHeight();
            const ImVec2 sp     = ImGui::GetCursorScreenPos();
            const float  sw     = ImGui::GetContentRegionAvail().x;
            ImGui::Dummy(ImVec2(sw, line_h));
            if (model_.status_serial() != status_seen_serial_)
            {
                status_seen_serial_ = model_.status_serial();
                status_shown_at_    = ImGui::GetTime();
            }
            const float status_a =
                status_alpha(ImGui::GetTime() - status_shown_at_, model_.status_is_error());
            if (!model_.status().empty() && status_a > 0.0f)
            {
                const std::string message = visual_order(model_.status());
                ImDrawList*       sdl     = ImGui::GetWindowDrawList();
                sdl->PushClipRect(sp, ImVec2(sp.x + sw, sp.y + line_h), true);
                sdl->AddText(
                    sp,
                    ui::to_imu32(model_.status_is_error() ? th.error : th.text_secondary, status_a),
                    message.c_str());
                sdl->PopClipRect();
                if (ImGui::IsItemHovered() && ImGui::CalcTextSize(message.c_str()).x > sw)
                    ImGui::SetTooltip("%s", message.c_str());
            }
            ImGui::Dummy(ImVec2(0.0f, ui::tokens::SPACE_1 * s));
        }

        // ── Keyboard: up / down / left / right / enter ──
        const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (focused)
        {
            // Arrows and Enter belong to the list, not the plot behind it.
            ImGui::SetNextFrameWantCaptureKeyboard(true);
            const int  before = model_.selected();
            const auto move   = [this](int delta)
            {
                if (ImGui::GetIO().KeyShift)
                    model_.extend_selection(delta);
                else
                    model_.move_selection(delta);
            };
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
                move(1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
                move(-1);
            if (ImGui::IsKeyPressed(ImGuiKey_PageDown))
                move(10);
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp))
                move(-10);
            // In a search text Ctrl+A and Escape are for the text.
            if (!search_active || search_buf_[0] == '\0')
            {
                if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)
                    && !model_.select_file_fields())
                    model_.set_status("No fields are shown here. Expand a topic first", false);
                if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ui::list_had_keys()
                    && model_.selected_field_count() > 1)
                    model_.select(static_cast<size_t>(model_.selected()));
            }
            if (!search_active)
            {
                if (ImGui::IsKeyPressed(ImGuiKey_RightArrow))
                    model_.expand_selected();
                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
                    model_.collapse_selected();
            }
            if ((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))
                && model_.selected() >= 0)
            {
                pending_         = Pending::PlotRow;   // PlotRow toggles containers
                pending_row_     = static_cast<size_t>(model_.selected());
                pending_several_ = model_.selected_field_count() > 1;
            }
            if (model_.selected() != before)
                scroll_to_sel_ = true;
        }

        // ── Tree ──
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::to_imvec4(th.bg_secondary, 0.0f));
        if (ImGui::BeginChild("##data_tree", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None))
            draw_rows(nullptr);
        ImGui::EndChild();
        draw_xy_drag();
        ImGui::PopStyleColor();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);

    run_pending_actions();
}

void DataSidebar::draw_rows(ImFont* /*icon_font*/)
{
    const auto&                 th   = ui::theme();
    const float                 s    = ui::overlay_scale();
    const std::vector<DataRow>& rows = model_.rows();
    ImDrawList*                 dl   = ImGui::GetWindowDrawList();

    const float row_h  = ImGui::GetTextLineHeight() + 2.0f * ui::tokens::ROW_PADDING_V * s;
    const float indent = ui::tokens::SPACE_4 * s;
    const float chev_w = ui::tokens::ICON_XS * s + ui::tokens::SPACE_1 * s;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    // The user may have deleted a series the sidebar plotted.
    model_.drop_dead_series();
    const int    sel     = model_.selected();
    const size_t several = model_.selected_field_count();
    // A provider without sources shows its hint, wrapped over as many lines
    // as it needs: those rows are taller, so the clipper (which needs one row
    // height) is only used when there is none.
    bool has_hint_rows = false;
    for (const DataRow& row : rows)
        has_hint_rows = has_hint_rows || row.kind == RowKind::Empty;

    auto draw_row = [&](int i)
    {
        const DataRow& r = rows[static_cast<size_t>(i)];
        ImGui::PushID(i);
        const ImVec2 p     = ImGui::GetCursorScreenPos();
        const float  avail = ImGui::GetContentRegionAvail().x;
        float        x     = p.x + ui::tokens::SPACE_1 * s + static_cast<float>(r.depth) * indent;
        const float  ty    = p.y + std::floor((row_h - ImGui::GetTextLineHeight()) * 0.5f);

        if (r.kind == RowKind::Empty)
        {
            // Hint; clicking it runs the provider's "open" action if any.
            DataProvider*     prov = model_.provider(r.provider);
            const std::string open = prov ? prov->open_label() : std::string();
            const float       wrap_w =
                std::max(40.0f * s, p.x + avail - ui::tokens::SPACE_2 * s - (x + chev_w));
            const float text_h  = ImGui::CalcTextSize(r.label.c_str(), nullptr, false, wrap_w).y;
            const float hint_h  = std::max(row_h, text_h + 2.0f * ui::tokens::ROW_PADDING_V * s);
            const bool  clicked = ImGui::InvisibleButton("##empty", ImVec2(avail, hint_h));
            const bool  hovered = ImGui::IsItemHovered();
            dl->AddText(
                ImGui::GetFont(),
                ImGui::GetFontSize(),
                ImVec2(x + chev_w, ty),
                ui::to_imu32(hovered && !open.empty() ? th.text_secondary : th.text_tertiary),
                r.label.c_str(),
                nullptr,
                wrap_w);
            if (hovered && !r.label.empty())
            {
                if (open.empty())
                    ImGui::SetTooltip("%s", r.label.c_str());
                else
                    ImGui::SetTooltip("%s\nClick to %s", r.label.c_str(), open.c_str());
            }
            if (clicked && !open.empty())
            {
                pending_     = Pending::OpenProvider;
                pending_row_ = static_cast<size_t>(i);
            }
            ImGui::PopID();
            return;
        }

        DataProvider*     prov = model_.provider(r.provider);
        const DataSource* src =
            r.kind != RowKind::Provider ? &model_.sources(r.provider)[r.source] : nullptr;
        const DataField* field = r.kind == RowKind::Field && src ? &src->fields[r.field] : nullptr;
        const bool       disabled = field && field->disabled;
        const bool       unloaded =
            r.kind == RowKind::Source && src && src->state == DataSource::State::NotLoaded;
        const Series* plotted = field ? model_.plotted_series(static_cast<size_t>(i)) : nullptr;

        const bool lead     = sel == i;
        const bool selected = model_.is_selected(static_cast<size_t>(i));
        if (ImGui::Selectable("##row",
                              selected,
                              ImGuiSelectableFlags_AllowDoubleClick,
                              ImVec2(avail, row_h)))
        {
            const ImGuiIO& io = ImGui::GetIO();
            // Ctrl and Shift select more fields; a file or a topic unfolds as ever.
            if (io.KeyCtrl || io.KeyShift)
            {
                if (io.KeyShift && r.kind == RowKind::Field)
                    model_.extend_selection_to(static_cast<size_t>(i), io.KeyCtrl);
                else if (r.kind == RowKind::Field)
                    model_.toggle_field(static_cast<size_t>(i));
            }
            else
                model_.select(static_cast<size_t>(i));
            if (is_container(r.kind))
            {
                pending_     = Pending::ToggleRow;
                pending_row_ = static_cast<size_t>(i);
            }
            else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !io.KeyCtrl
                     && !io.KeyShift)
            {
                pending_     = Pending::PlotRow;
                pending_row_ = static_cast<size_t>(i);
            }
        }
        if (scroll_to_sel_ && lead)
        {
            if (!ImGui::IsItemVisible())
                ImGui::SetScrollHereY(0.5f);
            scroll_to_sel_ = false;
        }
        const bool hovered = ImGui::IsItemHovered();
        if (selected)
        {
            // Clear selection marker (the keyboard target): tint + accent bar.
            dl->AddRectFilled(p,
                              ImVec2(p.x + avail, p.y + row_h),
                              ui::to_imu32(th.accent_muted, 0.55f),
                              ui::tokens::RADIUS_SM * s);
            if (lead)
                dl->AddRectFilled(p, ImVec2(p.x + 2.0f * s, p.y + row_h), ui::to_imu32(th.accent));
        }

        // Drag a field onto a plot, with the others that are selected.
        if (r.kind == RowKind::Field && !disabled && ImGui::BeginDragDropSource())
        {
            const auto fields = model_.fields_of(
                selected ? model_.selected_fields() : std::vector<size_t>{static_cast<size_t>(i)});
            // The drop target for one field knows no new subplots.
            const bool        can_apart = model_.can_plot_in_new_subplot(fields);
            const bool        apart     = can_apart && ImGui::GetIO().KeyShift;
            const DragPayload payload   = fields.size() > 1 || apart
                                              ? DataSidebarModel::drag_payload(fields)
                                              : model_.drag_payload(static_cast<size_t>(i));
            if (!payload.empty())
                ImGui::SetDragDropPayload(payload.type.c_str(),
                                          payload.data.data(),
                                          payload.data.size());
            if (fields.size() > 1)
                ImGui::Text("%zu signals", fields.size());
            else
                ImGui::TextUnformatted(visual_order(r.label).c_str());
            if (can_apart)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(th.text_secondary));
                if (fields.size() > 1)
                    ImGui::TextUnformatted(apart ? "A new subplot for each"
                                                 : "Shift: a new subplot for each");
                else
                    ImGui::TextUnformatted(apart ? "In a new subplot" : "Shift: in a new subplot");
                ImGui::PopStyleColor();
            }
            ImGui::EndDragDropSource();
        }

        if (selected && ImGui::IsMouseClicked(ImGuiMouseButton_Right)
            && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup))
            xy_press_ = model_.selected_xy();

        if (unloaded && hovered)
            ImGui::SetItemTooltip("%s\nNot loaded. Click to load it", src->name.c_str());
        if (r.kind == RowKind::Field && hovered && src)
        {
            const DataField&  f       = src->fields[r.field];
            const std::string why_not = f.reason.empty()         ? "Not numeric: cannot be plotted"
                                        : f.detail == NOT_LISTED ? "Not listed: " + f.reason
                                                                 : f.reason;
            const size_t      several = selected ? model_.selected_field_count() : 1;
            std::string how = plotted ? "Plotted. Double-click or Enter to remove it from the plot"
                                      : "Double-click or Enter to plot, or drag onto a plot";
            if (several > 1)
                how = model_.plotted_count(model_.fields_of(model_.selected_fields())) == several
                          ? "Enter to remove the " + std::to_string(several)
                                + " selected signals from the plot"
                          : "Enter to plot the " + std::to_string(several)
                                + " selected signals, or drag them onto a plot";
            if (const auto xy = several == 2 ? model_.selected_xy() : std::nullopt)
                how += "\nDrag with the right button for " + model_.xy_text(*xy);
            ImGui::SetItemTooltip("%s / %s%s%s%s%s\n%s",
                                  src->name.c_str(),
                                  f.group.c_str(),
                                  f.group.empty() ? "" : "/",
                                  f.name.c_str(),
                                  f.detail.empty() ? "" : "  ",
                                  f.detail.c_str(),
                                  disabled ? why_not.c_str() : how.c_str());
        }

        // Context menu, styled like the app's other menus (S2-16): the
        // panel's own zero item spacing made the rows touch.  The style
        // stays pushed for the "Plot as" submenu too.
        const auto& menu_colors = ui::theme();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(ui::tokens::SPACE_2 * s, ui::tokens::SPACE_2 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, ui::tokens::RADIUS_LG * s);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(ui::tokens::SPACE_2 * s, ui::tokens::SPACE_2 * s));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ui::to_imvec4(menu_colors.bg_elevated, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(menu_colors.border_subtle, 0.4f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(ui::tokens::SPACE_8 * s * 5.0f, 0.0f),
                                            ImVec2(FLT_MAX, FLT_MAX));
        if (ImGui::BeginPopupContextItem("##ctx"))
        {
            // The menu of one of several selected fields is for them all.
            if (!selected)
                model_.select(static_cast<size_t>(i));
            auto pick = [&](Pending what)
            {
                pending_     = what;
                pending_row_ = static_cast<size_t>(i);
            };
            if (r.kind == RowKind::Field && selected && several > 1)
            {
                draw_selection_menu();
            }
            else if (r.kind == RowKind::Field)
            {
                if (ImGui::MenuItem("Plot", plotted ? nullptr : "Enter", false, !disabled))
                    pick(Pending::PlotAgain);
                // Plot as > Line / Scatter / Bar / Histogram / States (S2-38): the
                // columns of files, whose plotted line nothing else holds on to.
                const bool words = src && src->fields[r.field].words;
                const bool file  = prov && ((csv_ && prov == csv_) || prov->id() == "logs");
                if (src && file && model_.can_plot_as()
                    && ImGui::BeginMenu("Plot as", !disabled && !words))
                {
                    for (PlotKind kind : ALL_PLOT_KINDS)
                        if (ImGui::MenuItem(plot_kind_name(kind)))
                        {
                            pick(Pending::PlotAs);
                            pending_kind_ = kind;
                        }
                    ImGui::EndMenu();
                }
                if (model_.has_placer())
                {
                    if (prov && prov->plots_at_once()
                        && ImGui::MenuItem("Plot in New Subplot", nullptr, false, !disabled))
                        pick(Pending::PlotInNewSubplot);
                    if (ImGui::MenuItem("Plot in New Figure", nullptr, false, !disabled))
                        pick(Pending::PlotInNewFigure);
                    if (src && prov && !disabled
                        && prov->same_fields(src->key, src->fields[r.field].key).size() > 1
                        && ImGui::MenuItem("Plot of All Files in New Subplot"))
                        pick(Pending::PlotSameFields);
                }
                if (plotted && ImGui::MenuItem("Remove from Plot", "Enter"))
                    pick(Pending::PlotRow);
                ImGui::Separator();
                if (ImGui::MenuItem("Copy Name") && src)
                {
                    const DataField&  f    = src->fields[r.field];
                    const std::string full = f.group.empty() ? f.name : f.group + "/" + f.name;
                    ImGui::SetClipboardText(full.c_str());
                }
                // CSV: choose the column the file's other columns are plotted
                // against (the Column Picker's X choice is kept here too).
                if (src && csv_ && prov == csv_)
                {
                    const int  col  = static_cast<int>(src->fields[r.field].key);
                    const bool is_x = csv_->file_x_column(src->key) == col;
                    if (!is_x && ImGui::MenuItem("Use as X", nullptr, false, !disabled && !words))
                    {
                        csv_->set_x_column(src->key, col);
                        last_refresh_time_ = -1.0;
                    }
                    if (is_x && ImGui::MenuItem("Plot Against Row Number"))
                    {
                        csv_->set_x_column(src->key, -1);
                        last_refresh_time_ = -1.0;
                    }
                }
            }
            RowMenuState ms;
            ms.source_row     = r.kind == RowKind::Source && src;
            ms.state          = src ? src->state : DataSource::State::Static;
            ms.can_close      = prov && prov->supports_close();
            ms.can_follow     = ms.source_row && prov && prov->supports_follow(src->key);
            ms.can_reload     = ms.source_row && prov && prov->supports_reload(src->key);
            ms.can_replace    = prov && prov->supports_replace();
            ms.can_show_table = prov && prov == csv_ && open_table_;
            ms.can_add_to_plots =
                prov && prov->supports_add_to_plots() && ms.state != DataSource::State::NotLoaded;
            const std::string path =
                ms.source_row && prov && shift_file_ ? prov->source_path(src->key) : std::string();
            ms.can_shift  = !path.empty();
            ms.can_expand = is_container(r.kind) && !model_.filtering()
                            && ms.state != DataSource::State::NotLoaded;
            ms.provider_actions =
                prov && (r.kind == RowKind::Provider || r.kind == RowKind::Source);
            const std::string open_label    = ms.provider_actions ? prov->open_label() : "";
            const std::string details_label = ms.provider_actions ? prov->details_label() : "";
            ms.has_open                     = !open_label.empty();
            ms.has_details                  = !details_label.empty();
            for (const RowMenuItem item : row_menu_items(ms))
            {
                switch (item)
                {
                    case RowMenuItem::Start:
                        if (ImGui::MenuItem("Start"))
                            pick(Pending::StartSource);
                        break;
                    case RowMenuItem::Load:
                        if (ImGui::MenuItem("Load"))
                            pick(Pending::StartSource);
                        break;
                    case RowMenuItem::Stop:
                        if (ImGui::MenuItem("Stop"))
                            pick(Pending::StopSource);
                        break;
                    case RowMenuItem::ExpandOrCollapse:
                        if (ImGui::MenuItem(r.expanded ? "Collapse" : "Expand"))
                            pick(Pending::ToggleRow);
                        break;
                    case RowMenuItem::Open:
                        if (ImGui::MenuItem(open_label.c_str()))
                            pick(Pending::OpenProvider);
                        break;
                    case RowMenuItem::Details:
                        if (ImGui::MenuItem(details_label.c_str()))
                            pick(Pending::DetailsProvider);
                        break;
                    case RowMenuItem::Table:
                        if (ImGui::MenuItem("Show as Table"))
                            pick(Pending::ShowTable);
                        break;
                    case RowMenuItem::Follow:
                        if (ImGui::MenuItem("Follow", nullptr, prov->is_followed(src->key)))
                            pick(Pending::FollowSource);
                        ImGui::SetItemTooltip("Show new rows as they are written to the file.\n"
                                              "At most the newest 5 million are kept.");
                        break;
                    case RowMenuItem::Reload:
                        if (ImGui::MenuItem("Reload"))
                            pick(Pending::ReloadSource);
                        break;
                    case RowMenuItem::Replace:
                        if (ImGui::MenuItem("Replace File..."))
                            pick(Pending::ReplaceSource);
                        break;
                    case RowMenuItem::AddToPlots:
                    {
                        const bool can = prov->can_add_to_plots(src->key);
                        if (ImGui::MenuItem("Add to These Plots", nullptr, false, can))
                            pick(Pending::AddToPlots);
                        ImGui::SetItemTooltip("%s",
                                              can ? "Draws the fields that the plots show of "
                                                    "another file, from this one too"
                                                  : "The plots on screen show no field of another "
                                                    "file that this one has too");
                        break;
                    }
                    case RowMenuItem::Shift:
                        if (ImGui::MenuItem("Shift in Time...",
                                            nullptr,
                                            false,
                                            plotted_file_(path)))
                            shift_file_(path);
                        if (!plotted_file_(path))
                            ImGui::SetItemTooltip("No curve of this file is plotted");
                        break;
                    case RowMenuItem::Separator:
                        ImGui::Separator();
                        break;
                    case RowMenuItem::Close:
                        if (ImGui::MenuItem("Close"))
                            pick(Pending::CloseSource);
                        break;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);

        // ── Row contents ──
        dl->PushClipRect(p, ImVec2(p.x + avail, p.y + row_h), true);
        if (is_container(r.kind))
        {
            draw_icon(dl,
                      r.expanded && !unloaded ? Icon::ChevronDown : Icon::ChevronRight,
                      ui::tokens::ICON_XS * s * 0.8f,
                      ImVec2(x, p.y),
                      row_h,
                      ui::to_imu32(th.text_tertiary));
            x += chev_w;
        }
        else
        {
            // A plotted field carries a dot in its series' colour.
            if (plotted)
            {
                const spectra::Color& c = plotted->color();
                dl->AddCircleFilled(ImVec2(x + chev_w * 0.5f - 1.0f * s, p.y + row_h * 0.5f),
                                    3.5f * s,
                                    ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 1.0f)));
            }
            x += chev_w;
        }

        ImU32 label_col = ui::to_imu32(disabled ? th.text_tertiary : th.text_primary);
        if (r.kind == RowKind::Provider && prov)
        {
            x += draw_icon(dl,
                           prov->icon(),
                           ui::tokens::ICON_XS * s,
                           ImVec2(x, p.y),
                           row_h,
                           ui::to_imu32(th.accent))
                 + ui::tokens::SPACE_2 * s;
        }
        else if (r.kind == RowKind::Source && src && src->state != DataSource::State::Static)
        {
            const ui::Color dot = src->state == DataSource::State::Running   ? th.success
                                  : src->state == DataSource::State::Faulted ? th.error
                                                                             : th.text_tertiary;
            const float     rad = 3.5f * s;
            dl->AddCircleFilled(ImVec2(x + rad, p.y + row_h * 0.5f), rad, ui::to_imu32(dot));
            x += rad * 2.0f + ui::tokens::SPACE_2 * s;
        }
        else if (r.kind == RowKind::Group)
        {
            label_col = ui::to_imu32(th.text_secondary);
        }

        // Right-aligned detail / count.
        std::string right;
        if (unloaded)
            right = src->detail;
        else if (is_container(r.kind))
            right = std::to_string(r.count);
        else
            right = r.detail;
        float right_w = 0.0f;
        if (!right.empty())
        {
            right_w = ImGui::CalcTextSize(right.c_str()).x;
            dl->AddText(ImVec2(p.x + avail - ui::tokens::SPACE_2 * s - right_w, ty),
                        ui::to_imu32(th.text_tertiary),
                        visual_order(right).c_str());
            right_w += ui::tokens::SPACE_3 * s;
        }
        if (r.kind == RowKind::Source && src && !src->warning.empty())
        {
            right_w += ui::tokens::ICON_XS * s;
            draw_icon(dl,
                      Icon::Warning,
                      ui::tokens::ICON_XS * s,
                      ImVec2(p.x + avail - ui::tokens::SPACE_2 * s - right_w, p.y),
                      row_h,
                      ui::to_imu32(th.warning));
            right_w += ui::tokens::SPACE_2 * s;
        }
        dl->PopClipRect();

        // The end of a long name often holds the difference: cut the middle.
        const float label_max = p.x + avail - ui::tokens::SPACE_2 * s - right_w;
        const auto  label     = fit_label_middle(r.label,
                                            std::max(0.0f, label_max - x),
                                            LabelFont::Label,
                                            [](const std::string& text, LabelFont)
                                            { return ImGui::CalcTextSize(text.c_str()).x; });
        dl->PushClipRect(p, ImVec2(std::max(x, label_max), p.y + row_h), true);
        dl->AddText(ImVec2(x, ty), label_col, visual_order(label.text).c_str());
        dl->PopClipRect();

        // Fields have a tooltip of their own.
        if (r.kind != RowKind::Field && !unloaded
            && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        {
            const bool  file = r.kind == RowKind::Source && src;
            std::string more = file ? src->tooltip : std::string();
            if (file && !src->warning.empty())
                more += (more.empty() ? "" : "\n") + src->warning;
            if (label.truncated || !more.empty())
                ImGui::SetTooltip(
                    "%s\n%s",
                    r.label.c_str(),
                    more.empty() ? (std::to_string(r.count) + " fields").c_str() : more.c_str());
        }

        ImGui::PopID();
    };

    if (has_hint_rows && rows.size() <= 2000)
    {
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
            draw_row(i);
    }
    else
    {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()), row_h);
        if (scroll_to_sel_ && sel >= 0)
            clipper.IncludeItemByIndex(sel);
        while (clipper.Step())
        {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                draw_row(i);
        }
        clipper.End();
    }
    ImGui::PopStyleVar();

    if (rows.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(th.text_tertiary));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(model_.filtering() ? "Nothing matches the search."
                                                  : "No data sources are available.");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
}

// The context menu of several selected fields.
void DataSidebar::draw_selection_menu()
{
    const std::vector<size_t> rows   = model_.selected_fields();
    const auto                fields = model_.fields_of(rows);
    const std::string         what   = signals_text(fields.size());
    const auto                pick   = [this](Pending action)
    {
        pending_         = action;
        pending_several_ = true;
    };
    const size_t plotted = model_.plotted_count(fields);
    if (ImGui::MenuItem(("Plot " + what).c_str(), plotted == 0 ? "Enter" : nullptr))
        pick(Pending::PlotAgain);
    const bool all_csv = std::ranges::all_of(
        rows,
        [this](size_t row)
        { return csv_ && model_.provider(model_.rows()[row].provider) == csv_; });
    if (all_csv && model_.can_plot_as() && ImGui::BeginMenu("Plot as"))
    {
        for (PlotKind kind : ALL_PLOT_KINDS)
            if (ImGui::MenuItem(plot_kind_name(kind)))
            {
                pick(Pending::PlotAs);
                pending_kind_ = kind;
            }
        ImGui::EndMenu();
    }
    if (auto xy = model_.selected_xy())
        for (int i = 0; i < 2; ++i)
        {
            if (ImGui::MenuItem(("Plot " + visual_order(model_.xy_text(*xy))).c_str()))
            {
                pick(Pending::PlotXy);
                pending_xy_ = *xy;
            }
            std::swap(xy->x, xy->y);
        }
    if (model_.can_plot_in_new_subplot(fields))
    {
        if (ImGui::MenuItem("Plot in New Subplot"))
            pick(Pending::PlotInNewSubplot);
        const bool few = fields.size() <= DataSidebarModel::MAX_NEW_SUBPLOTS;
        if (ImGui::MenuItem(("Plot in " + std::to_string(fields.size()) + " New Subplots").c_str(),
                            nullptr,
                            false,
                            few))
            pick(Pending::PlotApart);
        if (!few && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("At most %zu new subplots at a time",
                              DataSidebarModel::MAX_NEW_SUBPLOTS);
    }
    if (model_.has_placer() && ImGui::MenuItem("Plot in New Figure"))
        pick(Pending::PlotInNewFigure);
    if (plotted > 0
        && ImGui::MenuItem(("Remove " + signals_text(plotted) + " from Plot").c_str(),
                           plotted == fields.size() ? "Enter" : nullptr))
        pick(Pending::Remove);
    ImGui::Separator();
    if (ImGui::MenuItem("Copy Names"))
    {
        std::string names;
        for (const size_t row : rows)
        {
            const DataRow&   r = model_.rows()[row];
            const DataField& f = model_.sources(r.provider)[r.source].fields[r.field];
            names += (names.empty() ? "" : "\n") + (f.group.empty() ? "" : f.group + "/") + f.name;
        }
        ImGui::SetClipboardText(names.c_str());
    }
}

// Dragging the two selected fields with the right button, as in PlotJuggler: one over the
// other.  With the left one they are plotted over the time.
void DataSidebar::draw_xy_drag()
{
    if (!xy_press_)
        return;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Left)
        || ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        xy_press_.reset();
        return;
    }
    // A row takes the left button only, so the drag is not one of an item.
    if (!ImGui::IsMouseDragging(ImGuiMouseButton_Right)
        || !ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern))
        return;
    // Dropped once this button is up.  Without a button it is on the first plot it is over.
    ImGui::GetCurrentContext()->DragDropMouseButton = ImGuiMouseButton_Right;
    ImGui::SetDragDropPayload(XY_FIELDS_DRAG_TYPE, &*xy_press_, sizeof(XyFields));
    ImGui::TextUnformatted(visual_order(model_.xy_text(*xy_press_)).c_str());
    ImGui::EndDragDropSource();
}

void DataSidebar::run_selection_action()
{
    using Place       = DataSidebarModel::PlotPlace;
    const auto fields = model_.fields_of(model_.selected_fields());
    switch (std::exchange(pending_, Pending::None))
    {
        case Pending::PlotRow:
            model_.toggle_fields(fields);
            break;
        case Pending::PlotAgain:
            model_.plot_fields(fields, model_.current_target());
            break;
        case Pending::PlotAs:
            model_.plot_fields_as(fields, model_.current_target(), pending_kind_);
            break;
        case Pending::PlotInNewSubplot:
            model_.plot_fields_in(fields, Place::NewSubplot);
            break;
        case Pending::PlotApart:
            model_.plot_fields_apart(fields);
            break;
        case Pending::PlotInNewFigure:
            model_.plot_fields_in(fields, Place::NewFigure);
            break;
        case Pending::Remove:
            model_.remove_fields(fields);
            break;
        case Pending::PlotXy:
            model_.plot_xy(pending_xy_, model_.current_target());
            break;
        default:
            break;
    }
}

void DataSidebar::run_pending_actions()
{
    if (std::exchange(pending_several_, false))
    {
        run_selection_action();
        return;
    }
    const Pending what = pending_;
    pending_           = Pending::None;
    if (what == Pending::None)
        return;
    const auto& rows = model_.rows();
    if (pending_row_ >= rows.size())
        return;
    const DataRow r    = rows[pending_row_];
    DataProvider* prov = model_.provider(r.provider);
    if (!prov)
        return;
    const bool     in_source = r.kind != RowKind::Provider && r.kind != RowKind::Empty;
    const uint64_t src_key   = in_source ? model_.sources(r.provider)[r.source].key : 0;
    // A file that is not loaded has nothing to unfold yet.
    if (r.kind == RowKind::Source && (what == Pending::PlotRow || what == Pending::ToggleRow)
        && model_.sources(r.provider)[r.source].state == DataSource::State::NotLoaded)
    {
        prov->set_source_running(src_key, true);
        last_refresh_time_ = -1.0;
        return;
    }

    switch (what)
    {
        case Pending::PlotRow:
            // Double-click / Enter: plot the field, or take it off the plot
            // again when it is on it.
            if (r.kind == RowKind::Field)
                model_.toggle_row(pending_row_);
            else
                model_.toggle_expanded(pending_row_);
            break;
        case Pending::PlotAgain:
            if (r.kind == RowKind::Field)
                model_.plot_row(pending_row_);
            break;
        case Pending::PlotAs:
            if (r.kind == RowKind::Field)
                model_.plot_row_as(pending_row_, pending_kind_);
            break;
        case Pending::PlotInNewSubplot:
        case Pending::PlotInNewFigure:
            if (r.kind == RowKind::Field)
                model_.plot_row_in(pending_row_,
                                   what == Pending::PlotInNewFigure
                                       ? DataSidebarModel::PlotPlace::NewFigure
                                       : DataSidebarModel::PlotPlace::NewSubplot);
            break;
        case Pending::PlotSameFields:
            if (r.kind == RowKind::Field)
                model_.plot_same_fields(pending_row_, DataSidebarModel::PlotPlace::NewSubplot);
            break;
        case Pending::AddToPlots:
            model_.set_status(prov->add_to_plots(src_key), false);
            break;
        case Pending::ToggleRow:
            model_.toggle_expanded(pending_row_);
            break;
        case Pending::StartSource:
        case Pending::StopSource:
            prov->set_source_running(src_key, what == Pending::StartSource);
            last_refresh_time_ = -1.0;
            break;
        case Pending::CloseSource:
            close_source_row(pending_row_);
            break;
        case Pending::FollowSource:
            prov->follow_source(src_key, !prov->is_followed(src_key));
            last_refresh_time_ = -1.0;
            break;
        case Pending::ReloadSource:
            prov->reload_source(src_key);
            break;
        case Pending::ReplaceSource:
            prov->replace_source(src_key);
            break;
        case Pending::ShowTable:
            for (const CsvProvider::File& f : csv_->files())
                if (f.id == src_key)
                {
                    open_table_(f.path, f.data->options.table);
                    break;
                }
            break;
        case Pending::OpenProvider:
            prov->open();
            last_refresh_time_ = -1.0;
            break;
        case Pending::DetailsProvider:
            prov->open_details();
            break;
        case Pending::PlotApart:
        case Pending::Remove:
        case Pending::PlotXy:
        case Pending::None:
            break;
    }
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::ui::data_sidebar
