#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/spectra_app_shell.hpp"

    #include <algorithm>
    #include <cmath>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "io/export_registry.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/plot_kind.hpp"
    #include "ui/commands/series_clipboard.hpp"
    #include "ui/commands/welcome_actions.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data_sidebar/data_sidebar.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/imgui/platform_windows.hpp"
    #include "ui/input/input.hpp"
    #include "ui/input/tool_hints.hpp"
    #include "ui/layout/layout_manager.hpp"
    #include "ui/overlay/axis_readout.hpp"
    #include "ui/overlay/custom_transform_dialog.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/knob_manager.hpp"
    #include "ui/overlay/marker_actions.hpp"
    #include "ui/overlay/marker_table.hpp"
    #include "ui/overlay/readout_format.hpp"
    #include "ui/settings/settings_panel.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/shell/app_menu_skeleton.hpp"
    #include "ui/shell/docking_text.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/logs/log_browser_panel.hpp"
    #include "ui/topics/topics_panel.hpp"
    #include "ui/workspace/layout_session.hpp"

    #include <cfloat>
    #include <filesystem>
    #include <utility>
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"

namespace spectra::ui::shell
{
namespace
{
using spectra::ui::Icon;

// What a panel beside the canvas needs at least to be of use, at UI scale 1.
constexpr float SIDE_PANEL_WIDTH = 240.0f;

    #ifdef IMGUI_HAS_DOCK
constexpr ImGuiDockNodeFlags DOCK_SPACE_FLAGS =
    ImGuiDockNodeFlags_PassthruCentralNode | ImGuiDockNodeFlags_NoDockingOverCentralNode;
    #endif

// command_id (optional) names the registry command the item stands for, so
// the menu shows its shortcut.
MenuAction make_toggle_action(const char*           label,
                              std::function<bool()> checked,
                              std::function<void()> on_click,
                              Icon                  icon,
                              const char*           command_id = "")
{
    MenuAction action;
    action.command_id = command_id;
    action.label      = label;
    action.icon       = static_cast<uint16_t>(icon);
    action.checked    = std::move(checked);
    action.on_click   = std::move(on_click);
    return action;
}
}   // namespace

// ─── SpectraCanvasHost ───────────────────────────────────────────────────────

SpectraCanvasHost::SpectraCanvasHost(spectra::ImGuiIntegration* imgui, spectra::LayoutManager* lm)
    : CanvasHost(lm), imgui_(imgui)
{
}

void SpectraCanvasHost::draw()
{
    if (!imgui_)
        return;
    auto* shell = imgui_->app_shell();
    if (!shell)
        return;
    if (auto* fig = shell->current_figure())
        imgui_->draw_canvas_content(*fig);
}

// ─── SpectraNavRail ──────────────────────────────────────────────────────────

SpectraNavRail::SpectraNavRail(spectra::ImGuiIntegration* imgui, PanelRegistry* registry)
    : NavRail(registry), imgui_(imgui)
{
}

void SpectraNavRail::build_items(std::vector<NavItem>& out) const
{
    if (!imgui_)
        return;

    // "Label (Key)" when the item's command has a shortcut.
    auto with_key = [this](const std::string& label, const std::string& command_id)
    {
        const std::string key =
            menu_shortcut_text(imgui_->shortcut_manager_, imgui_->command_registry_, command_id);
        return key.empty() ? label : label + " (" + key + ")";
    };

    // The 2D-only tools (Select, Zoom, Measure, Annotate, ROI) are dimmed in a
    // figure of 3D plots, with the reason in the tooltip.
    const bool only_3d = imgui_->only_3d_plots();

    auto add_tool = [&](Icon icon, const char* label, ToolMode mode)
    {
        const bool is_2d_only = only_3d && !tool_works_in_3d(mode);
        NavItem    item;
        item.icon    = icon;
        item.label   = label;
        item.id      = label;
        item.tooltip = imgui_->tool_tooltip(label, mode);
        if (is_2d_only)
            item.tooltip += " (2D plots only — 3D uses drag to orbit, Shift+drag to pan)";
        else if (only_3d && mode == ToolMode::Pan)
            item.tooltip = "3D Orbit / Pan (drag to orbit, Shift+drag or middle-drag to pan)";
        item.tool_mode = true;
        item.dimmed    = is_2d_only;
        item.is_active = [imgui = imgui_, mode]() { return imgui->shown_tool() == mode; };
        item.on_click  = [imgui = imgui_, mode]() { imgui->set_interaction_mode(mode); };
        out.push_back(std::move(item));
    };

    add_tool(Icon::MousePointer, "Select", ToolMode::Select);
    add_tool(Icon::Hand, "Pan", ToolMode::Pan);
    add_tool(Icon::ZoomIn, "Zoom", ToolMode::BoxZoom);

    NavItem sep1;
    sep1.is_section_header = true;
    sep1.label             = "##sep1";
    out.push_back(std::move(sep1));

    add_tool(Icon::Ruler, "Measure", ToolMode::Measure);
    add_tool(Icon::Cursors, "Cursors", ToolMode::Cursors);
    add_tool(Icon::Comment, "Annotate", ToolMode::Annotate);
    add_tool(Icon::VectorSquare, "ROI", ToolMode::ROI);

    NavItem sep2;
    sep2.is_section_header = true;
    sep2.label             = "##sep2";
    out.push_back(std::move(sep2));

    {
        // Data tips: opens a popover listing them (go to / remove / clear all,
        // undoable) instead of deleting them all on a click.
        const size_t n = imgui_->data_interaction_ && imgui_->current_figure_
                             ? figure_marker_indices(imgui_->data_interaction_->markers(),
                                                     *imgui_->current_figure_)
                                   .size()
                             : 0;
        NavItem      markers;
        markers.icon      = Icon::MapPin;
        markers.label     = "Data Tips";   // the app's one name for them (QA S4-37)
        markers.id        = "markers";
        markers.tooltip   = "Data tips (" + std::to_string(n) + ")";
        markers.is_active = [this]() { return markers_popover_open_; };
        markers.on_click  = [this]() { markers_popover_open_ = !markers_popover_open_; };
        out.push_back(std::move(markers));
    }

    {
        NavItem xform;
        xform.icon      = Icon::MagicWand;
        xform.label     = "Transform";
        xform.id        = "transform";
        xform.tooltip   = "Transform data (derivative, FFT, custom...)";
        xform.is_active = [imgui = imgui_]() { return imgui->custom_transform_dialog_.is_open(); };
        xform.on_click  = [imgui = imgui_]() { imgui->open_transform_dialog(); };
        out.push_back(std::move(xform));
    }

    NavItem sep3;
    sep3.is_section_header = true;
    sep3.label             = "##sep3";
    out.push_back(std::move(sep3));

    NavRail::build_items(out);

    if (auto* shell = imgui_->app_shell())
    {
        for (NavItem& item : out)
        {
            if (item.is_section_header || item.id.empty() || item.id.rfind("core.", 0) != 0)
                continue;

            // SettingsPanel gates its own draw() on an internal visible_ flag that is
            // independent of the PanelRegistry entry used for menu/nav bookkeeping, so
            // toggling the registry panel alone never opens the window. Drive the real
            // panel directly instead.
            if (item.id == "core.settings")
            {
                item.tooltip    = with_key(item.label, "panel.open_settings");
                item.pin_bottom = true;
                item.is_active  = [imgui = imgui_]()
                { return imgui->settings_panel() && imgui->settings_panel()->is_visible(); };
                item.on_click = [imgui = imgui_]()
                {
                    if (auto* sp = imgui->settings_panel())
                        sp->set_visible(!sp->is_visible());
                };
                continue;
            }

            const std::string panel_id = item.id;
            item.tooltip   = with_key(item.label, SpectraAppShell::panel_command_id(panel_id));
            item.is_active = [shell, panel_id]() { return shell->panel_visible(panel_id); };
            item.on_click  = [shell, panel_id]() { shell->toggle_panel(panel_id); };
        }
    }

    NavItem help    = help_rail_item([imgui = imgui_]() { return imgui->command_registry(); });
    help.tooltip    = with_key(help.tooltip, "help.shortcuts");
    help.pin_bottom = true;
    out.push_back(std::move(help));

    // Panels of add-ons are registered after Settings: drawn below it, they would leave
    // the rail at the bottom while its middle is empty.
    std::ranges::stable_partition(out, [](const NavItem& item) { return !item.pin_bottom; });
}

void SpectraNavRail::draw()
{
    if (!imgui_ || !layout_manager_ || !imgui_->show_nav_rail_)
        return;

    const spectra::Rect bounds = layout_manager_->nav_rail_rect();
    if (bounds.w < 1.0f || bounds.h < 1.0f)
        return;

    // Wheel-scrollable (no scrollbar): on windows too short for every item
    // even at the smallest cells, all stay reachable.
    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground;

    const float rail_w = bounds.w;
    const float ui_s   = layout_manager_->ui_scale();
    const float pad_y  = ui::tokens::SPACE_3 * ui_s;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, pad_y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));

    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(rail_w, bounds.h), ImGuiCond_Always);

    if (ImGui::Begin("##navrail", nullptr, flags))
    {
        {
            ImDrawList* dl            = ImGui::GetWindowDrawList();
            const float right_edge    = bounds.x + rail_w;
            const float shadow_spread = ui::tokens::ELEVATION_1_SPREAD;
            for (int i = 0; i < 4; ++i)
            {
                const float t     = static_cast<float>(i) / 4.0f;
                const float alpha = 0.09f * (1.0f - t);
                const float off   = shadow_spread * t;
                dl->AddRectFilled(ImVec2(right_edge, bounds.y),
                                  ImVec2(right_edge + off + 1.0f, bounds.y + bounds.h),
                                  IM_COL32(0, 0, 0, static_cast<int>(alpha * 255)));
            }
            const auto& c = ui::theme();
            dl->AddLine(ImVec2(right_edge - 1.0f, bounds.y),
                        ImVec2(right_edge - 1.0f, bounds.y + bounds.h),
                        ImGui::ColorConvertFloat4ToU32(
                            ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.52f)),
                        1.0f);
        }

        ImFont*     label_font = imgui_->font_heading_;
        const float btn_w      = rail_w;

        std::vector<NavItem> items;
        build_items(items);

        int button_count = 0;
        int sep_count    = 0;
        for (const NavItem& item : items)
        {
            if (item.is_section_header)
                ++sep_count;
            else
                ++button_count;
        }

        const float scale = layout_manager_->nav_rail_cell_scale(button_count, sep_count);

        auto draw_separator = [&]()
        {
            ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_2 * scale));
            const float sep_inset = ui::tokens::SPACE_4 * scale;
            ImVec2      p0        = ImVec2(ImGui::GetWindowPos().x + sep_inset,
                               std::floor(ImGui::GetCursorScreenPos().y));
            ImVec2      p1        = ImVec2(ImGui::GetWindowPos().x + rail_w - sep_inset, p0.y);
            ImGui::GetWindowDrawList()->AddLine(
                p0,
                p1,
                IM_COL32(static_cast<int>(ui::theme().border_subtle.r * 255),
                         static_cast<int>(ui::theme().border_subtle.g * 255),
                         static_cast<int>(ui::theme().border_subtle.b * 255),
                         32),
                1.0f);
            ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_2 * scale));
        };

        // Grouping: the tool-mode buttons (one is always active) sit on a
        // shared tray drawn behind them (channel 0); Settings and Help are
        // pinned to the bottom edge of the rail.  When the others do not fit
        // above them, those scroll there and these two stay where they are.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        int pinned_count = 0;
        for (const NavItem& item : items)
            if (item.pin_bottom)
                ++pinned_count;
        // Cells stop shrinking at the smallest size, separators follow the scale.
        const float btn_h = LayoutManager::NAV_RAIL_CELL_HEIGHT
                            * std::max(scale,
                                       LayoutManager::NAV_RAIL_CELL_HEIGHT_MIN
                                           / LayoutManager::NAV_RAIL_CELL_HEIGHT);
        const float pinned_h = static_cast<float>(pinned_count) * btn_h;
        const float pin_y    = bounds.y + bounds.h - pad_y - pinned_h;
        const float room_h   = pin_y - bounds.y - pad_y;
        const float needed_h = static_cast<float>(button_count - pinned_count) * btn_h
                               + static_cast<float>(sep_count) * 2.0f * ui::tokens::SPACE_2 * scale;
        const bool scrolls = needed_h > room_h + 1.0f;
        // On a rail so short that hardly anything fits above them they scroll too.
        const bool fixed_pins = pinned_count > 0 && scrolls && room_h >= 2.0f * btn_h;
        // The scroll arrows have rows of their own: the upper one in the padding of the
        // rail, the lower one above the pinned buttons or in the padding.
        const float   arrow_h = fixed_pins ? ui::tokens::SPACE_4 * ui_s : 0.0f;
        spectra::Rect room    = bounds;   // the part that scrolls
        if (scrolls)
        {
            room.y += pad_y - ui::tokens::SPACE_1 * scale;
            room.h = (fixed_pins ? pin_y - arrow_h : bounds.y + bounds.h - pad_y) - room.y;
        }
        const float room_bottom = room.y + room.h;
        if (scrolls)
            ImGui::PushClipRect(ImVec2(room.x, room.y), ImVec2(room.x + room.w, room_bottom), true);
        ImVec2 content_end(0.0f, 0.0f);

        bool  pinned_placed = false;
        float tray_top      = -1.0f;
        float tray_bottom   = -1.0f;
        auto  flush_tray    = [&]()
        {
            if (tray_top < 0.0f)
                return;
            const auto& c     = ui::theme();
            const float inset = ui::tokens::SPACE_1 * scale;
            // Half way between the rail's frame and the highlight of a button.
            const float inset_x =
                0.5f * (LayoutManager::NAV_RAIL_FRAME_INSET * ui_s + ui::tokens::SPACE_2 * scale);
            dl->ChannelsSetCurrent(0);
            const ImVec2 t0(bounds.x + inset_x, tray_top - inset);
            const ImVec2 t1(bounds.x + rail_w - inset_x, tray_bottom + inset);
            dl->AddRectFilled(t0,
                              t1,
                              ImGui::ColorConvertFloat4ToU32(
                                  ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.75f)),
                              ui::tokens::RADIUS_MD * ui_s);
            dl->AddRect(
                t0,
                t1,
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.border_default.r, c.border_default.g, c.border_default.b, 0.45f)),
                ui::tokens::RADIUS_MD * ui_s);
            dl->ChannelsSetCurrent(1);
            tray_top = tray_bottom = -1.0f;
        };

        for (const NavItem& item : items)
        {
            if (item.is_section_header)
            {
                flush_tray();
                draw_separator();
                continue;
            }
            if (item.pin_bottom && !pinned_placed)
            {
                pinned_placed     = true;
                const float cur_y = ImGui::GetCursorScreenPos().y;
                if (fixed_pins)
                {
                    // Room below the others, so that the last one scrolls into view.
                    flush_tray();
                    ImGui::Dummy(ImVec2(0.0f, arrow_h + pinned_h));
                    content_end = ImGui::GetCurrentWindow()->DC.CursorMaxPos;
                    ImGui::PopClipRect();
                }
                if (fixed_pins || pin_y > cur_y)
                {
                    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, pin_y));
                    // Hairline above the pinned group.
                    const float sep_inset = ui::tokens::SPACE_4 * scale;
                    dl->AddLine(ImVec2(bounds.x + sep_inset, std::floor(pin_y) - 1.0f),
                                ImVec2(bounds.x + rail_w - sep_inset, std::floor(pin_y) - 1.0f),
                                IM_COL32(static_cast<int>(ui::theme().border_subtle.r * 255),
                                         static_cast<int>(ui::theme().border_subtle.g * 255),
                                         static_cast<int>(ui::theme().border_subtle.b * 255),
                                         32),
                                1.0f);
                }
            }
            if (!item.tool_mode)
                flush_tray();
            const bool active = item.is_active && item.is_active();
            if (item.dimmed)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.42f);
            ImGui::PushID(item.id.c_str());   // two panels may have the same name
            const bool clicked = imgui_->icon_label_button_rail(ui::icon_str(item.icon),
                                                                item.label.c_str(),
                                                                active,
                                                                imgui_->font_icon_,
                                                                label_font,
                                                                btn_w,
                                                                scale,
                                                                item.tooltip.c_str());
            ImGui::PopID();
            if (item.dimmed)
                ImGui::PopStyleVar();
            if (clicked && !item.dimmed)
            {
                if (item.on_click)
                    item.on_click();
                if (item.id == "markers" && markers_popover_open_)
                    markers_popover_fresh_ = true;
            }
            if (item.tool_mode)
            {
                if (tray_top < 0.0f)
                    tray_top = ImGui::GetItemRectMin().y;
                tray_bottom = ImGui::GetItemRectMax().y;
            }
            if (item.id == "markers")
            {
                // The part that shows; the popover stays level with it when it is scrolled away.
                const ImVec2 lo    = ImGui::GetItemRectMin();
                const ImVec2 hi    = ImGui::GetItemRectMax();
                markers_btn_x_     = lo.x;
                markers_btn_y_     = std::max(lo.y, room.y);
                markers_btn_x1_    = hi.x;
                markers_btn_y1_    = std::min(hi.y, room_bottom);
                markers_popover_y_ = std::max(std::min(lo.y, room_bottom - btn_h), room.y);
            }
        }
        flush_tray();
        // Where the fixed buttons are must not count for the length of the scrolled part.
        if (fixed_pins)
            ImGui::GetCurrentWindow()->DC.CursorMaxPos = content_end;
        else if (scrolls)
            ImGui::PopClipRect();
        dl->ChannelsMerge();
        if (scrolls)
        {
            const float frame = LayoutManager::NAV_RAIL_FRAME_INSET * ui_s;
            const float below = fixed_pins ? pin_y : bounds.y + bounds.h - frame;
            const float step  = std::max(room.h - btn_h, btn_h);
            scroll_arrow("##rail_up",
                         {bounds.x + frame,
                          bounds.y + frame,
                          bounds.w - 2.0f * frame,
                          room.y - bounds.y - frame},
                         -step);
            scroll_arrow(
                "##rail_down",
                {bounds.x + frame, room_bottom, bounds.w - 2.0f * frame, below - room_bottom},
                step);
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(5);

    draw_markers_popover();
}

void SpectraNavRail::scroll_arrow(const char* id, const spectra::Rect& row, float step)
{
    // QA S3-34: on a window too short for every item, even at the smallest
    // cells, the rail scrolls with the wheel.  An arrow says where more is; a
    // click on it scrolls there.
    const float scroll_y = ImGui::GetScrollY();
    if (step < 0.0f ? scroll_y <= 0.5f : scroll_y >= ImGui::GetScrollMaxY() - 0.5f)
        return;

    const ImRect  bb(ImVec2(row.x, row.y), ImVec2(row.x + row.w, row.y + row.h));
    const ImGuiID item = ImGui::GetID(id);
    ImGui::PushClipRect(bb.Min, bb.Max, false);
    bool hovered = false;
    if (ImGui::ItemAdd(bb, item))
    {
        if (ImGui::ButtonBehavior(bb, item, &hovered, nullptr))
            ImGui::SetScrollY(std::clamp(scroll_y + step, 0.0f, ImGui::GetScrollMaxY()));

        const auto& c     = ui::theme();
        const auto& color = hovered ? c.accent : c.text_primary;
        const float dy = std::min(row.h * 0.25f, ui::tokens::SPACE_1 * layout_manager_->ui_scale());
        const float half_w = dy * 1.6f;
        const float dir    = step < 0.0f ? 1.0f : -1.0f;
        const ImVec2 mid   = bb.GetCenter();
        ImVec2       base0(mid.x - half_w, mid.y + dir * dy);
        ImVec2       base1(mid.x + half_w, mid.y + dir * dy);
        if (step > 0.0f)
            std::swap(base0, base1);
        ImGui::GetWindowDrawList()->AddTriangleFilled(
            base0,
            base1,
            ImVec2(mid.x, mid.y - dir * dy),
            ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, 0.85f)));
    }
    ImGui::PopClipRect();
}

void SpectraNavRail::draw_markers_popover()
{
    const bool fresh       = markers_popover_fresh_;
    markers_popover_fresh_ = false;
    if (!markers_popover_open_)
        return;
    auto*   di  = imgui_->data_interaction_;
    Figure* fig = imgui_->current_figure_;
    if (!di || !fig)
    {
        markers_popover_open_ = false;
        return;
    }

    const auto&                    c       = ui::theme();
    spectra::ImGuiIntegration*     imgui   = imgui_;
    spectra::UndoManager*          undo    = imgui_->undo_manager_;
    const spectra::CurrentFigureFn cur_fig = [imgui]() { return imgui->current_figure_; };
    spectra::FigureLookup          lookup;
    lookup.id_of   = imgui_->get_figure_id_;
    lookup.resolve = imgui_->get_figure_ptr_;

    ImGui::SetNextWindowPos(ImVec2(markers_btn_x1_ + ui::tokens::SPACE_2, markers_popover_y_),
                            ImGuiCond_Always);
    const std::vector<size_t> indices  = figure_marker_indices(di->markers(), *fig);
    const auto                tip_text = [](const spectra::DataMarker& m)
    {
        const Axes* ax   = m.axes.get();
        std::string text = marker_series_name(m) + "   "
                           + (m.is_3d ? format_compact_value(m.data_x)
                                      : ui::format_axis_value(ax, ui::ReadoutAxis::X, m.data_x, 5))
                           + ", "
                           + (m.is_3d ? format_compact_value(m.data_y)
                                      : ui::format_axis_value(ax, ui::ReadoutAxis::Y, m.data_y, 5));
        if (m.is_3d)
            text += ", " + format_compact_value(m.data_z);
        return text;
    };
    // Wide enough (scales with the UI font) that no value is clipped, except beside a
    // very long name.
    float text_w = 0.0f;
    for (const size_t i : indices)
        text_w = std::max(text_w, ImGui::CalcTextSize(tip_text(di->markers()[i]).c_str()).x);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float       em    = ImGui::GetFontSize();
    const float width = text_w + ImGui::CalcTextSize("Differences from").x + ImGui::GetFrameHeight()
                        + 2.0f * (style.FramePadding.x + ui::tokens::SPACE_3 + style.ItemSpacing.x);
    ImGui::SetNextWindowSize(ImVec2(std::clamp(width, 22.0f * em, 38.0f * em), 0.0f),
                             ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_3, ui::tokens::SPACE_3));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_MD);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
                          ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoFocusOnAppearing;
    bool hovered = false;
    if (ImGui::Begin("##MarkersPopover", nullptr, flags))
    {
        hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows
                                         | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

        if (imgui_->font_heading_)
            ImGui::PushFont(imgui_->font_heading_);
        ImGui::Text("DATA TIPS (%zu)", indices.size());
        if (imgui_->font_heading_)
            ImGui::PopFont();
        ImGui::Spacing();

        int remove_idx = -1;
        if (indices.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(c.text_secondary.r,
                                         c.text_secondary.g,
                                         c.text_secondary.b,
                                         c.text_secondary.a));
            ImGui::TextUnformatted("No data tips yet.");
            ImGui::TextUnformatted("Click a point in Pan mode to pin one.");
            ImGui::PopStyleColor();
        }
        else
        {
            // Rows are as tall as the trash button (icon font) so they do not
            // overlap; the list scrolls past 8 rows.
            float icon_h = ImGui::GetFrameHeight();
            if (imgui_->font_icon_)
            {
                ImGui::PushFont(imgui_->font_icon_);
                icon_h = ImGui::GetFrameHeight();
                ImGui::PopFont();
            }
            const float row_h = std::max(ImGui::GetFrameHeight(), icon_h);
            const float max_h = 8.0f * (row_h + ImGui::GetStyle().ItemSpacing.y);
            ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, max_h));
            ImGui::BeginChild("##MarkerList", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY);
            for (size_t row = 0; row < indices.size(); ++row)
            {
                const DataMarker& m = di->markers()[indices[row]];
                ImGui::PushID(static_cast<int>(indices[row]));

                // Series colour dot
                const ImVec2         p  = ImGui::GetCursorScreenPos();
                const float          r  = row_h * 0.18f;
                const Series*        s  = m.series.get();
                const spectra::Color sc = s ? s->color() : m.color;
                ImGui::GetWindowDrawList()->AddCircleFilled(
                    ImVec2(p.x + r + 2.0f, p.y + row_h * 0.5f),
                    r,
                    ImGui::ColorConvertFloat4ToU32(ImVec4(sc.r, sc.g, sc.b, 1.0f)));
                ImGui::Dummy(ImVec2(r * 2.0f + 6.0f, row_h));
                ImGui::SameLine();

                const std::string text    = tip_text(m);
                const float       trash_w = row_h;
                if (ImGui::Selectable(text.c_str(),
                                      false,
                                      ImGuiSelectableFlags_None,
                                      ImVec2(ImGui::GetContentRegionAvail().x - trash_w
                                                 - ImGui::GetStyle().ItemSpacing.x,
                                             row_h)))
                {
                    center_view_on_marker(m, *fig, undo, lookup);
                }
                if (ImGui::IsItemHovered() && !m.is_3d)
                    ImGui::SetTooltip("Go to this data tip");
                ImGui::SameLine();
                if (imgui_->font_icon_)
                    ImGui::PushFont(imgui_->font_icon_);
                const bool rm = ImGui::SmallButton(ui::icon_str(Icon::Trash));
                if (imgui_->font_icon_)
                    ImGui::PopFont();
                if (rm)
                    remove_idx = static_cast<int>(indices[row]);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Remove data tip");
                ImGui::PopID();
            }
            ImGui::EndChild();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        // Which tip dx and dy of the copied table count from.
        if (indices.size() > 1)
        {
            const auto   tip  = [&](size_t row) { return tip_text(di->markers()[indices[row]]); };
            const size_t from = marker_reference(di->markers(), indices);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Differences from");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##reference", tip(from).c_str()))
            {
                for (size_t row = 0; row < indices.size(); ++row)
                {
                    ImGui::PushID(static_cast<int>(row));
                    if (ImGui::Selectable(tip(row).c_str(), row == from))
                        di->set_reference_marker(indices, indices[row]);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The data tip that dx and dy of the copied and exported\n"
                                  "table are measured from");
        }
        const auto run = [this](const char* id)
        {
            if (imgui_->command_registry_)
                imgui_->command_registry_->execute(id);
        };
        ImGui::BeginDisabled(indices.empty());
        if (ImGui::Button("Copy as TSV"))
            run("data.copy_data_tips");
        ImGui::SameLine();
        if (ImGui::Button("Export CSV..."))
            run("data.export_data_tips");
        ImGui::SameLine();
        if (ImGui::Button("Clear all"))
            clear_figure_markers_undoable(*di, *fig, undo, cur_fig);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Ctrl+Z to undo");
        ImGui::EndDisabled();

        if (remove_idx >= 0)
            remove_marker_undoable(*di, static_cast<size_t>(remove_idx), undo, cur_fig);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    // Close on Esc or a click outside the popover, its list and its rail button.
    const ImVec2 mouse     = ImGui::GetMousePos();
    const bool   on_button = mouse.x >= markers_btn_x_ && mouse.x <= markers_btn_x1_
                           && mouse.y >= markers_btn_y_ && mouse.y <= markers_btn_y1_;
    if (!fresh && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)
        && ((ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hovered && !on_button)
            || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        markers_popover_open_ = false;
}

// ─── SpectraAppShell ─────────────────────────────────────────────────────────

SpectraAppShell::SpectraAppShell(spectra::ImGuiIntegration* imgui) : imgui_(imgui) {}

void SpectraAppShell::set_layout_manager(spectra::LayoutManager* lm)
{
    AppShell::set_layout_manager(lm);
    if (spectra_nav_)
        spectra_nav_->set_layout_manager(lm);
}

void SpectraAppShell::set_current_figure(spectra::Figure* figure)
{
    current_figure_ = figure;
}

void SpectraAppShell::ensure_initialized()
{
    if (!imgui_)
        return;

    if (!initialized_)
    {
        set_layout_manager(&imgui_->get_layout_manager());
        spectra_nav_ = std::make_unique<SpectraNavRail>(imgui_, &panels_);
        spectra_nav_->set_layout_manager(layout_manager_);
        nav_rail_.set_registry(&panels_);
        initialize();
    }

    if (!spectra_canvas_)
        spectra_canvas_ = dynamic_cast<SpectraCanvasHost*>(&canvas_host());
}

void SpectraAppShell::sync_before_frame()
{
    ensure_initialized();
    // Panels added later (a plugin's, e.g. the PX4 add-on's MAVLink panel)
    // join View > Panels.
    if (menus_populated_ && panels_.revision() != bound_panels_revision_)
    {
        menu_bar_.bind_panel_registry(panels_, "View", "Panels", panel_menu_hooks());
        bound_panels_revision_ = panels_.revision();
    }
    sync_panel_state_from_imgui();
    sync_file_menu();
}

SpectraNavRail& SpectraAppShell::spectra_nav_rail()
{
    ensure_initialized();
    return *spectra_nav_;
}

const SpectraNavRail& SpectraAppShell::spectra_nav_rail() const
{
    return *spectra_nav_;
}

SpectraCanvasHost& SpectraAppShell::spectra_canvas_host()
{
    ensure_initialized();
    return *spectra_canvas_;
}

bool SpectraAppShell::panel_visible(std::string_view id) const
{
    const Panel* panel = panels_.find(id);
    return panel && panel->visible();
}

bool SpectraAppShell::set_panel_visible(std::string_view id, bool visible)
{
    // Pushing the registry back to ImGui below writes every core panel: start
    // from what ImGui shows now, or a panel's stale registry state comes back
    // (opening a log from the start page opened the Inspector, QA S1-19).
    sync_panel_state_from_imgui();
    if (!panels_.set_visible(id, visible))
        return false;
    sync_panel_state_to_imgui();
    return true;
}

bool SpectraAppShell::toggle_panel(std::string_view id)
{
    sync_panel_state_from_imgui();
    if (!panels_.toggle(id))
        return false;
    sync_panel_state_to_imgui();
    return true;
}

std::map<std::string, bool> SpectraAppShell::capture_panel_visibility() const
{
    return panels_.capture_visibility();
}

std::vector<std::string> SpectraAppShell::open_panels() const
{
    std::vector<std::string> open;
    for (const std::string& id : side_panels_)
        if (panel_visible(id))
            open.push_back(id);
    for (const Panel* panel : panels_.all())
        if (panel->visible() && panel->id() != "core.settings"
            && std::ranges::find(open, panel->id()) == open.end())
            open.push_back(panel->id());
    return open;
}

std::string SpectraAppShell::docking() const
{
    std::vector<std::string> titles;
    for (const Panel* panel : panels_.all())
        if (may_dock(*panel))
            titles.push_back(panel->title());
    size_t      size = 0;
    const char* text = ImGui::SaveIniSettingsToMemory(&size);
    return docking_text({text, size}, titles);
}

void SpectraAppShell::restore_panels(const std::vector<std::string>& open,
                                     const std::string&              docking)
{
    ensure_initialized();
    if (!imgui_)
        return;
    #ifdef IMGUI_HAS_DOCK
    if (!docking.empty())
    {
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;   // or it is not read
        ImGui::LoadIniSettingsFromMemory(docking.data(), docking.size());
        for (const Panel* panel : panels_.all())
        {
            const auto* known = ImGui::FindWindowSettingsByID(ImHashStr(panel->title().c_str()));
            if (known && known->DockId != 0)
                placed_panels_.insert(panel->id());
        }
    }
    #endif
    open_only(open, /*addons_too=*/false);
}

void SpectraAppShell::reset_panels(const std::vector<std::string>& open)
{
    docking_.reset();
    placed_panels_.clear();
    for (const Panel* panel : panels_.all())
        if (may_dock(*panel))
            reset_panels_.insert(panel->id());
    open_only(open, /*addons_too=*/true);
}

void SpectraAppShell::open_only(const std::vector<std::string>& open, bool addons_too)
{
    if (!imgui_)
        return;
    sync_panel_state_from_imgui();
    side_panels_.clear();
    const auto is_side = [](const Panel& p)
    { return may_dock(p) || p.id() == "core.data" || p.id() == "core.inspector"; };
    for (const std::string& id : open)
    {
        Panel* panel = panels_.find(id);
        if (!panel || id == "core.settings")
            continue;   // of an add-on that is not there now
        panel->set_visible(true);
        // They had room when they were left: none is closed for another one.
        if (is_side(*panel))
            side_panels_.push_back(id);
    }
    for (Panel* panel : panels_.all())
        if ((addons_too || is_core_panel_id(panel->id())) && panel->id() != "core.settings"
            && std::ranges::find(open, panel->id()) == open.end())
            panel->set_visible(false);
    // Here, because opening the sidebar below would put the keyboard in its search.
    if (const Panel* data = panels_.find("core.data"))
        imgui_->get_layout_manager().set_left_panel_visible(data->visible());
    sync_panel_state_to_imgui();
}

void SpectraAppShell::draw_nav_rail()
{
    ensure_initialized();
    if (spectra_nav_)
        spectra_nav_->draw();
}

void SpectraAppShell::draw_status_bar()
{
    ensure_initialized();
    sync_status_bar_segments();
    status_bar_.draw();
}

void SpectraAppShell::draw_menus_inline()
{
    if (!imgui_)
        return;

    menu_bar_.draw_inline(
        [this](const char* label, const spectra::ImGuiIntegration::MenuItemsFn& items)
        { imgui_->render_menubar_menu(label, items); },
        [this](const char* label) { return imgui_->menubar_menu_width(label); });
}

void SpectraAppShell::draw_registered_panels()
{
    if (!imgui_ || !current_figure_)
        return;
    for (Panel* panel : panels_.all())
    {
        if (panel->visible())
            draw_panel(*panel);
    }
}

void SpectraAppShell::draw_movable_panels()
{
    if (!imgui_)
        return;
    for (Panel* panel : panels_.all())
    {
        if (panel->visible() && may_dock(*panel))
            draw_panel(*panel);
    }
}

void SpectraAppShell::draw_panel(Panel& panel)
{
    if (!may_dock(panel))
    {
        panel.draw();
        return;
    }
    const PlatformWindowScope may_leave_the_window;
    if (!prepare_dock(panel))
        return;
    docking_.before_panel();
    panel.draw();
    if (docking_.after_panel(panel))
        set_panel_visible(panel.id(), false);
}

bool SpectraAppShell::may_dock(const Panel& panel)
{
    return panel.movable() || panel.dock_share() > 0.0f || !is_core_panel_id(panel.id());
}

void SpectraAppShell::follow_shown_panels()
{
    int count = 0;
    for (const Panel* panel : panels_.all())
        count += panel->visible() && may_dock(*panel) ? 1 : 0;
    docking_.panels_shown(count);
    make_room_for_new_panels();
    #ifdef IMGUI_HAS_DOCK
    // Hidden panels keep their places: Dear ImGui takes a panel out of a dock
    // space that is gone.
    if (count == 0 && main_dockspace_id_ != 0)
    {
        const ImGuiWindowClass panels = PanelDocking::window_class();
        ImGui::DockSpace(main_dockspace_id_,
                         ImVec2(0.0f, 0.0f),
                         DOCK_SPACE_FLAGS | ImGuiDockNodeFlags_KeepAliveOnly,
                         &panels);
    }
    #endif
}

// The Data sidebar, the Inspector and the docked sides; panels at the same side
// are tabs of one column.  0 when no panel is docked: the layout of the window
// makes room for the other two.
int SpectraAppShell::columns_beside_canvas() const
{
    bool left    = false;
    bool right   = false;
    int  columns = 0;
    for (const std::string& id : side_panels_)
    {
        const Panel& panel = *panels_.find(id);
        if (!may_dock(panel))
        {
            ++columns;
            continue;
        }
        // One that ImGui does not know yet goes to its usual side.
        const auto slot = ImGui::FindWindowByName(panel.title().c_str())
                              ? docking_.side_of(panel.title())
                              : std::optional(panel.default_slot());
        left            = left || slot == DockSlot::Left;
        right           = right || slot == DockSlot::Right;
    }
    return left || right ? columns + (left ? 1 : 0) + (right ? 1 : 0) : 0;
}

void SpectraAppShell::make_room_for_new_panels()
{
    std::erase_if(side_panels_, [this](const std::string& id) { return !panel_visible(id); });
    bool opened = false;
    for (const Panel* panel : panels_.all())
    {
        if (!panel->visible() || std::ranges::find(side_panels_, panel->id()) != side_panels_.end())
            continue;
        if (!may_dock(*panel) && panel->id() != "core.data" && panel->id() != "core.inspector")
            continue;
        side_panels_.push_back(panel->id());
        opened = true;
    }
    if (!opened || !imgui_)
        return;
    const float scale = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
    const float room  = ImGui::GetMainViewport()->Size.x
                       - imgui_->get_layout_manager().nav_rail_width() - CanvasRoom::MIN_CANVAS;
    while (side_panels_.size() > 1
           && static_cast<float>(columns_beside_canvas()) * SIDE_PANEL_WIDTH * scale > room)
    {
        const std::string oldest = side_panels_.front();
        side_panels_.erase(side_panels_.begin());
        set_panel_visible(oldest, false);
    }
}

bool SpectraAppShell::wants_dock_space() const
{
    for (const Panel* panel : panels_.all())
    {
        if (panel->visible() && may_dock(*panel))
            return true;
    }
    return false;
}

std::optional<spectra::Rect> SpectraAppShell::submit_dock_space(const spectra::Rect& workspace)
{
    #ifdef IMGUI_HAS_DOCK
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    ImGui::SetNextWindowPos(ImVec2(workspace.x, workspace.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(std::max(160.0f, workspace.w), std::max(120.0f, workspace.h)),
                             ImGuiCond_Always);
    const ImGuiWindowFlags host_flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking
        | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;

    std::optional<spectra::Rect> central_rect;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    if (ImGui::Begin("##SpectraDockHost", nullptr, host_flags))
    {
        main_dockspace_id_ = ImGui::GetID("##SpectraDockSpace");
        dock_workspace_    = workspace;
        docking_.before_dock_space(main_dockspace_id_, workspace);
        // Panels paint their own background.  Dear ImGui would paint one behind
        // all of them, over a scene that is drawn under the UI.
        canvas_room_.apply(main_dockspace_id_, ImGui::GetContentRegionAvail().x);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        const ImGuiWindowClass panels = PanelDocking::window_class();
        ImGui::DockSpace(main_dockspace_id_, ImVec2(0.0f, 0.0f), DOCK_SPACE_FLAGS, &panels);
        ImGui::PopStyleColor();
        canvas_room_.after_dock_space();
        docking_.after_dock_space();
        if (const ImGuiDockNode* central = canvas_node(main_dockspace_id_);
            central && central->Size.x > 0.0f && central->Size.y > 0.0f)
            central_rect =
                spectra::Rect{central->Pos.x, central->Pos.y, central->Size.x, central->Size.y};
        else
            central_rect = workspace;
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    return central_rect;
    #else
    (void)workspace;
    return std::nullopt;
    #endif
}

bool SpectraAppShell::prepare_dock(const Panel& panel)
{
    #ifdef IMGUI_HAS_DOCK
    const DockSlot slot = panel.default_slot();
    if (dock_dir_for(slot) < 0)
        return true;
    // A window ImGui already knows (this run or the saved settings) keeps
    // where the user put it.
    const char* title  = panel.title().c_str();
    const bool  forced = panel.dock_share() > 0.0f && !placed_panels_.contains(panel.id());
    if (reset_panels_.erase(panel.id()) == 0 && !forced
        && (ImGui::FindWindowByName(title) || ImGui::FindWindowSettingsByID(ImHashStr(title))))
        return true;
    const Rect& area  = dock_workspace_;
    const float scale = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
    docking_.dock(panel.title(),
                  slot,
                  forced ? panel.dock_share()
                         : comfortable_share(slot,
                                             std::max(dock_ratio_for(slot), panel.default_share()),
                                             area,
                                             scale,
                                             panel.default_width()));
    if (forced)
        placed_panels_.insert(panel.id());
    // The next dock space makes room for it.  Drawn now, it would float for a
    // frame, in a window of its own.
    return false;
    #else
    (void)panel;
    return true;
    #endif
}

bool SpectraAppShell::is_core_panel_id(std::string_view id)
{
    return id.rfind("core.", 0) == 0;
}

void SpectraAppShell::sync_status_bar_segments()
{
    status_bar_.clear();
    if (imgui_)
        imgui_->populate_status_bar(status_bar_);
}

void SpectraAppShell::sync_panel_state_from_imgui()
{
    if (!imgui_)
        return;

    auto& lm = imgui_->get_layout_manager();
    if (auto* p = panels_.find("core.data"))
        p->set_visible(lm.is_left_panel_visible());
    if (auto* p = panels_.find("core.inspector"))
        p->set_visible(lm.is_inspector_visible());
    if (auto* p = panels_.find("core.timeline"))
        p->set_visible(imgui_->show_timeline_);
    if (auto* p = panels_.find("core.plugins"))
        p->set_visible(imgui_->show_plugins_panel_);
    if (auto* p = panels_.find("core.topics"))
        p->set_visible(imgui_->topics_panel_ && imgui_->topics_panel_->is_visible());
    if (auto* p = panels_.find("core.logs"))
        p->set_visible(imgui_->log_browser_panel_ && imgui_->log_browser_panel_->is_visible());
    if (auto* p = panels_.find("core.table"))
        p->set_visible(imgui_->table_panel_.is_visible());
}

void SpectraAppShell::sync_panel_state_to_imgui()
{
    if (!imgui_)
        return;

    auto& lm = imgui_->get_layout_manager();
    if (const Panel* p = panels_.find("core.data"))
    {
        if (p->visible() && !lm.is_left_panel_visible() && imgui_->data_sidebar_)
            imgui_->data_sidebar_->focus_search();
        lm.set_left_panel_visible(p->visible());
    }
    if (const Panel* p = panels_.find("core.inspector"))
    {
        lm.set_inspector_visible(p->visible());
        imgui_->panel_open_ = p->visible();
    }
    if (const Panel* p = panels_.find("core.timeline"))
        imgui_->show_timeline_ = p->visible();
    if (const Panel* p = panels_.find("core.plugins"))
        imgui_->show_plugins_panel_ = p->visible();
    if (const Panel* p = panels_.find("core.topics"))
    {
        if (imgui_->topics_panel_)
            imgui_->topics_panel_->set_visible(p->visible());
    }
    if (const Panel* p = panels_.find("core.logs"))
    {
        if (imgui_->log_browser_panel_)
            imgui_->log_browser_panel_->set_visible(p->visible());
    }
    if (const Panel* p = panels_.find("core.table"))
        imgui_->table_panel_.set_visible(p->visible());
}

std::unique_ptr<CanvasHost> SpectraAppShell::create_canvas_host()
{
    return std::make_unique<SpectraCanvasHost>(imgui_, layout_manager_);
}

void SpectraAppShell::on_register_panels()
{
    if (!imgui_)
        return;

    auto add = [this](const char* id,
                      const char* title,
                      const char* category,
                      Icon        icon,
                      DockSlot    slot,
                      bool        default_visible,
                      auto        draw_fn)
    {
        PanelInfo info;
        info.id              = id;
        info.title           = title;
        info.category        = category;
        info.icon            = icon;
        info.slot            = slot;
        info.default_visible = default_visible;
        info.movable         = info.id == "core.plugins" || info.id == "core.topics"
                       || info.id == "core.logs" || info.id == "core.table";
        if (info.id == "core.logs")
            info.width = 480.0f;   // room for the messages and parameters of a log
        if (info.id == "core.table")
        {
            info.rail_label = "Table";
            info.share      = 0.4f;   // some rows also in a small window
        }
        panels().add(std::make_unique<CallbackPanel>(std::move(info), std::move(draw_fn)));
    };

    // Data sidebar (src/ui/data_sidebar/): docked left of the canvas; its
    // visibility lives in LayoutManager (see the sync functions).
    add("core.data",
        "Data",
        "Panels",
        Icon::Database,
        DockSlot::Left,
        false,
        [this](bool* /*p_open*/)
        {
            if (!imgui_->data_sidebar_)
                return;
            // ImGuiIntegration replaces its LayoutManager on init.
            imgui_->data_sidebar_->set_layout_manager(&imgui_->get_layout_manager());
            imgui_->data_sidebar_->draw(imgui_->font_heading_);
        });

    add("core.inspector",
        "Inspector",
        "Panels",
        Icon::Axes,
        DockSlot::Right,
        true,
        [this](bool* p_open)
        {
            if (!imgui_ || !current_figure_)
                return;
            if (p_open && !*p_open)
            {
                imgui_->get_layout_manager().set_inspector_visible(false);
                imgui_->panel_open_ = false;
                return;
            }
            imgui_->draw_inspector(*current_figure_);
        });

    add("core.timeline",
        "Timeline",
        "Panels",
        Icon::Timeline,
        DockSlot::Bottom,
        false,
        [this](bool* p_open)
        {
            if (p_open && !*p_open)
                imgui_->show_timeline_ = false;
            if (imgui_->show_timeline_ && imgui_->timeline_editor_)
                imgui_->draw_timeline_panel();
        });

    add("core.plugins",
        "Plugins",
        "Panels",
        Icon::Wrench,
        DockSlot::Right,
        false,
        [this](bool* p_open)
        {
            if (p_open && !*p_open)
                imgui_->show_plugins_panel_ = false;
            imgui_->draw_plugins_panel();
        });

    add("core.topics",
        "Topics",
        "Panels",
        Icon::Broadcast,
        DockSlot::Left,
        false,
        [this](bool* /*p_open*/)
        {
            if (imgui_->topics_panel_)
                imgui_->topics_panel_->draw(imgui_->current_figure_);
        });

    add("core.logs",
        "Log Browser",
        "Panels",
        Icon::FolderOpen,
        DockSlot::Left,
        false,
        [this](bool* /*p_open*/)
        {
            if (imgui_->log_browser_panel_)
                imgui_->log_browser_panel_->draw(imgui_->current_figure_);
        });

    add("core.table",
        ui::TablePanel::TITLE,
        "Panels",
        Icon::Table,
        DockSlot::Bottom,
        false,
        [this](bool* /*p_open*/) { imgui_->draw_table_panel(); });

    add("core.settings",
        "Settings",
        "Panels",
        Icon::Settings,
        DockSlot::Floating,
        false,
        [this](bool* /*p_open*/)
        {
            if (imgui_->settings_panel_)
                imgui_->settings_panel_->draw();
        });
}

std::string SpectraAppShell::panel_command_id(const std::string& panel_id)
{
    constexpr std::string_view prefix = "core.";
    if (panel_id == "core.settings")
        return "panel.open_settings";
    if (panel_id.rfind(prefix, 0) == 0)
        return "panel.toggle_" + panel_id.substr(prefix.size());
    return {};
}

PanelMenuHooks SpectraAppShell::panel_menu_hooks()
{
    PanelMenuHooks hooks;
    hooks.command_id = [](const std::string& id) { return panel_command_id(id); };
    // The general panels; a plugin's own panels go in its own menu.
    hooks.include = [](const Panel& p) { return p.category() == "Panels"; };
    // View > Panels ▸: the nav rail lists them too, and nine more rows made the
    // View menu taller than a 900 px window (QA S3-20, S3-33).
    hooks.cascade    = true;
    hooks.is_visible = [this](const std::string& id)
    {
        // SettingsPanel keeps its own visibility flag (see SpectraNavRail::build_items).
        if (id == "core.settings")
            return imgui_ && imgui_->settings_panel() && imgui_->settings_panel()->is_visible();
        return panel_visible(id);
    };
    hooks.toggle = [this](const std::string& id)
    {
        if (!imgui_)
            return;
        if (id == "core.settings")
        {
            if (auto* sp = imgui_->settings_panel())
                sp->set_visible(!sp->is_visible());
            return;
        }
        // Prefer the registered command so the menu, nav rail and keyboard shortcut
        // share one code path (including undo).
        const std::string cmd = panel_command_id(id);
        if (imgui_->command_registry_ && imgui_->command_registry_->find(cmd))
            imgui_->command_registry_->execute(cmd);
        else
            toggle_panel(id);
    };
    return hooks;
}

void SpectraAppShell::on_populate_menus(MenuBar& bar)
{
    if (!imgui_)
        return;

    CoreMenuHooks hooks;
    hooks.panel_visible     = [this](std::string_view id) { return panel_visible(id); };
    hooks.set_panel_visible = [this](std::string_view id, bool v) { set_panel_visible(id, v); };
    populate_core_menus(bar, imgui_, hooks);

    menus_populated_ = true;
}

void SpectraAppShell::populate_core_menus(MenuBar&                   bar,
                                          spectra::ImGuiIntegration* imgui,
                                          const CoreMenuHooks&       hooks)
{
    if (!imgui)
        return;

    bar.set_shortcut_resolver(
        [imgui](const std::string& command_id) {
            return menu_shortcut_text(imgui->shortcut_manager_,
                                      imgui->command_registry_,
                                      command_id);
        });

    // File, Edit, View, Plot, Axes, Transforms, Tools, Help.
    add_menu_skeleton(bar, {"Axes", "Transforms"});
    const RegistrySource registry = [imgui]() { return imgui->command_registry_; };

    // Menu item that runs a registry command and shows that command's shortcut,
    // a check mark while what it switches is on, and why it is greyed out.
    auto command = [imgui](const char* label, const char* command_id)
    {
        auto find = [imgui, id = std::string(command_id)]() -> const Command*
        { return imgui->command_registry_ ? imgui->command_registry_->find(id) : nullptr; };
        MenuAction action;
        action.label      = label;
        action.command_id = command_id;
        action.on_click   = [imgui, id = std::string(command_id)]()
        {
            if (imgui->command_registry_)
                imgui->command_registry_->execute(id);
        };
        action.tooltip = [find]()
        {
            const Command* cmd = find();
            return cmd ? cmd->unavailable_reason() : std::string();
        };
        action.enabled = [tooltip = action.tooltip]() { return tooltip().empty(); };
        if (const Command* cmd = find(); cmd && cmd->checked)
            action.checked = [find]()
            {
                const Command* now = find();
                return now && now->checked && now->checked();
            };
        return action;
    };

    // Same, greyed out while no figure is open (welcome screen): there is
    // nothing to save, export or close.
    auto figure_command = [imgui, &command](const char* label, const char* command_id)
    {
        MenuAction action = command(label, command_id);
        action.enabled    = [imgui]() { return imgui->current_figure_ != nullptr; };
        return action;
    };

    auto panel_visible = [hooks](std::string_view id)
    { return hooks.panel_visible && hooks.panel_visible(id); };

    // File: one save concept (the window's .spectra file); everything that
    // writes another format lives under Export.
    auto& file = bar.menu("File");
    file.add(command("New Figure", "figure.new"));
    // Only where the app can open windows (the GLFW app registers these).
    auto window_command = [imgui](const char* command_id)
    { return imgui->command_registry_ && imgui->command_registry_->find(command_id); };
    if (window_command("app.new_window"))
        file.add(command("New Window", "app.new_window"));
    file.add(command("Open...", "file.open"));
    file.add(command("Open Log...", "file.open_log"));
    file.add(command("Open Layout...", "file.open_layout"));
    {
        MenuAction recent;
        recent.label   = RECENT_LAYOUTS_MENU;   // filled by sync_recent_layouts_menu()
        recent.icon    = static_cast<uint16_t>(Icon::Clock);
        recent.cascade = true;
        recent.submenu.push_back({.label = "No Recent Files", .enabled = []() { return false; }});
        file.add(std::move(recent));
    }
    file.add_separator();
    file.add(figure_command("Save", "file.save"));
    file.add(figure_command("Save As...", "file.save_as"));
    // Export Figure..., Export Again, the formats and the shareable layout,
    // greyed out while no figure is open.
    file.add(figure_export_menu(registry,
                                "file.export_csv",
                                [imgui](const std::string&)
                                { return imgui->current_figure_ != nullptr; }));
    file.add(figure_command("Copy as Image", "file.copy_to_clipboard"));
    file.add_separator();
    MenuAction bindings = command("Data Bindings", "file.data_bindings");
    bindings.tooltip    = [imgui]() -> std::string
    {
        const Command* c = imgui->command_registry_
                               ? imgui->command_registry_->find("file.data_bindings")
                               : nullptr;
        return c ? c->unavailable_reason() : std::string();
    };
    bindings.enabled = [reason = bindings.tooltip]() { return reason().empty(); };
    file.add(std::move(bindings));
    file.add_separator();
    file.add(figure_command("Close Figure", "figure.close"));
    file.add(command("Close Window", "app.close_window"));
    file.add(command("Exit", "app.quit"));

    auto& edit = bar.menu("Edit");
    // "Undo Paste series" / "Redo Split right": name the step, grey out
    // when there is none.
    add_undo_redo_items(edit, registry, [imgui]() { return imgui->undo_manager_; });
    // The series clipboard (Ctrl+X / C / V, Delete), greyed out while there
    // is nothing selected or nothing to paste.  Adapter apps without these
    // commands get no items.
    {
        auto has_selection = [imgui]()
        {
            return imgui->selection_ctx_.type == ui::SelectionType::Series
                   && !imgui->selection_ctx_.selected_series.empty();
        };
        auto series_command = [imgui, &command, &edit](const char*           label,
                                                       const char*           command_id,
                                                       std::function<bool()> enabled)
        {
            if (!imgui->command_registry_ || !imgui->command_registry_->find(command_id))
                return;
            MenuAction action = command(label, command_id);
            action.enabled    = [imgui, id = std::string(command_id), enabled]()
            { return imgui->command_registry_->find(id) && enabled(); };
            edit.add(std::move(action));
        };
        if (imgui->command_registry_ && imgui->command_registry_->find("series.copy"))
            edit.add_separator();
        series_command("Cut Series", "series.cut", has_selection);
        series_command("Copy Series", "series.copy", has_selection);
        series_command("Paste Series",
                       "series.paste",
                       [imgui]()
                       {
                           return imgui->current_figure_ && imgui->series_clipboard_
                                  && imgui->series_clipboard_->has_data();
                       });
        series_command("Delete Series", "series.delete", has_selection);
    }

    auto& view = bar.menu("View");
    view.add(command("Fit Active Axes", "view.autofit"));
    view.add(command("Fit All Axes", "view.reset"));
    view.add(command("Fit Y to Visible", "view.fit_y_visible"));
    view.add(command("Keep Y Fitted", "view.keep_y_fitted"));
    view.add(command("Original View", "view.home"));
    // What is used less, and more often by its key, is in submenus: the whole menu fits
    // on a laptop screen (QA S3-20).
    {
        MenuAction zoom;
        zoom.label   = "Zoom and History";
        zoom.cascade = true;
        zoom.submenu.push_back(command("Zoom In", "view.zoom_in"));
        zoom.submenu.push_back(command("Zoom Out", "view.zoom_out"));
        zoom.submenu.push_back(command("Zoom to Cursors", "view.zoom_to_cursors"));
        zoom.submenu.push_back({.separator = true});
        zoom.submenu.push_back(command("Previous View", "view.back"));
        zoom.submenu.push_back(command("Next View", "view.forward"));
        view.add(std::move(zoom));
    }
    view.add(command("Grid", "view.toggle_grid"));
    view.add(command("Legend", "view.toggle_legend"));
    if (window_command("view.fullscreen"))
        view.add(command("Fullscreen Canvas", "view.fullscreen"));
    if (window_command("view.ui_scale_increase"))
    {
        MenuAction scale;
        scale.label   = "UI Scale";
        scale.cascade = true;
        scale.submenu.push_back(command("Larger", "view.ui_scale_increase"));
        scale.submenu.push_back(command("Smaller", "view.ui_scale_decrease"));
        scale.submenu.push_back(command("Reset (100%)", "view.ui_scale_reset"));
        view.add(std::move(scale));
    }
    {
        MenuAction view3d;
        view3d.label   = "3D View";
        view3d.cascade = true;
        view3d.submenu.push_back(command("Front", "view.3d_front"));
        view3d.submenu.push_back(command("Back", "view.3d_back"));
        view3d.submenu.push_back(command("Left", "view.3d_left"));
        view3d.submenu.push_back(command("Right", "view.3d_right"));
        view3d.submenu.push_back(command("Top", "view.3d_top"));
        view3d.submenu.push_back(command("Bottom", "view.3d_bottom"));
        view3d.submenu.push_back(command("Isometric", "view.3d_iso"));
        view3d.submenu.push_back({.separator = true});
        view3d.submenu.push_back(
            command("Toggle Perspective / Orthographic", "view.3d_toggle_projection"));
        view3d.submenu.push_back(command("Equal Aspect", "view.3d_equal_aspect"));
        view3d.submenu.push_back({.separator = true});
        view3d.submenu.push_back(command("Show XY in 2D", "view.show_xy"));
        view3d.submenu.push_back(command("Show XZ in 2D", "view.show_xz"));
        view3d.submenu.push_back(command("Show YZ in 2D", "view.show_yz"));
        view3d.submenu.push_back(command("Show in 3D", "view.show_3d"));
        view3d.submenu.push_back({.separator = true});
        MenuAction spikes = make_toggle_action(
            "3D Spike Lines",
            [imgui]()
            { return imgui->data_interaction_ && imgui->data_interaction_->spikes3d_active(); },
            [imgui]()
            {
                if (imgui->command_registry_)
                    imgui->command_registry_->execute("view.toggle_spikes_3d");
            },
            Icon::Crosshair);
        // Greyed out and unchecked on a figure without 3D axes, where it shows
        // nothing (QA S3-20).
        auto has_3d = [imgui]()
        {
            if (!imgui->current_figure_)
                return false;
            for (const auto& ax : imgui->current_figure_->all_axes())
                if (dynamic_cast<const Axes3D*>(ax.get()))
                    return true;
            return false;
        };
        spikes.enabled = has_3d;
        spikes.checked = [imgui, has_3d]() {
            return has_3d() && imgui->data_interaction_
                   && imgui->data_interaction_->spikes3d_active();
        };
        view3d.submenu.push_back(std::move(spikes));
        view.add(std::move(view3d));
    }
    // Crosshair readouts: the compare-at-X tooltip and how it reads the series.
    view.add(make_toggle_action(
        "Crosshair",
        [imgui]()
        { return imgui->data_interaction_ && imgui->data_interaction_->crosshair_active(); },
        [imgui]()
        {
            // Through the command: undoable, same as the C key.
            if (imgui->command_registry_)
                imgui->command_registry_->execute("view.toggle_crosshair");
        },
        Icon::Crosshair,
        "view.toggle_crosshair"));
    view.add(make_toggle_action(
        "Compare at X",
        [imgui]()
        {
            return imgui->data_interaction_ && imgui->data_interaction_->crosshair_active()
                   && imgui->data_interaction_->compare_enabled();
        },
        [imgui]()
        {
            if (imgui->command_registry_)
                imgui->command_registry_->execute("view.toggle_compare_at_x");
        },
        Icon::ChartLine,
        "view.toggle_compare_at_x"));
    MenuAction compare;
    compare.label   = "Compare Options";
    compare.cascade = true;
    compare.submenu.push_back(make_toggle_action(
        "Nearest Sample",
        [imgui]()
        {
            return imgui->data_interaction_
                   && imgui->data_interaction_->compare_mode()
                          == spectra::probe::ProbeMode::Nearest;
        },
        [imgui]()
        {
            if (imgui->command_registry_)
                imgui->command_registry_->execute("view.compare_toggle_nearest");
        },
        Icon::LineDotted));
    compare.submenu.push_back(make_toggle_action(
        "Sort by Value",
        [imgui]()
        {
            return imgui->data_interaction_
                   && imgui->data_interaction_->compare_sort()
                          == spectra::probe::CompareSort::ValueDescending;
        },
        [imgui]()
        {
            if (imgui->command_registry_)
                imgui->command_registry_->execute("view.compare_toggle_sort");
        },
        Icon::List));
    view.add(std::move(compare));
    // Undoable, like "Clear all" in the nav rail's data-tip popover.
    view.add({.label      = "Remove All Data Tips",
              .command_id = "view.clear_data_tips",
              .on_click =
                  [imgui]()
              {
                  if (imgui->command_registry_)
                      imgui->command_registry_->execute("view.clear_data_tips");
              },
              .enabled =
                  [imgui]()
              {
                  return imgui->data_interaction_ && imgui->current_figure_
                         && !figure_marker_indices(imgui->data_interaction_->markers(),
                                                   *imgui->current_figure_)
                                 .empty();
              }});
    view.add(command("Remove Cursors", "view.clear_cursors"));
    {
        // Colour vision deficiency preview: view only, never exported.
        MenuAction cvd;
        cvd.label   = "Color Vision Preview";
        cvd.icon    = static_cast<uint16_t>(Icon::Eye);
        cvd.cascade = true;   // one row, not five
        for (ui::CVDType type : {ui::CVDType::None,
                                 ui::CVDType::Protanopia,
                                 ui::CVDType::Deuteranopia,
                                 ui::CVDType::Tritanopia,
                                 ui::CVDType::Achromatopsia})
        {
            MenuAction item = command(
                type == ui::CVDType::None ? "Off (Normal Vision)" : ui::cvd_type_label(type),
                "");
            item.command_id = std::string("view.cvd.") + ui::cvd_type_id(type);
            item.on_click   = [imgui, id = item.command_id]()
            {
                if (imgui->command_registry_)
                    imgui->command_registry_->execute(id);
            };
            item.checked = [imgui, type]()
            { return imgui->theme_mgr_ && imgui->theme_mgr_->cvd_preview() == type; };
            cvd.submenu.push_back(std::move(item));
        }
        view.add(std::move(cvd));
    }
    view.add_separator();
    // Panes: split the canvas, arrange the open figures, undo with Ctrl+Z.
    {
        auto split_only = [imgui](MenuAction action)
        {
            action.enabled = [imgui]()
            { return imgui->dock_system_ && imgui->dock_system_->is_split(); };
            action.tooltip = [imgui]() -> std::string
            {
                return imgui->dock_system_ && imgui->dock_system_->is_split()
                           ? std::string()
                           : std::string("The canvas is not split");
            };
            return action;
        };
        view.add(figure_command("Split Right", "view.split_right"));
        view.add(figure_command("Split Down", "view.split_down"));
        MenuAction arrange;
        arrange.label   = "Arrange Figures";
        arrange.cascade = true;
        arrange.submenu.push_back(command("Side by Side", "view.arrange_side_by_side"));
        arrange.submenu.push_back(command("Stacked", "view.arrange_stacked"));
        arrange.submenu.push_back(command("Grid", "view.arrange_grid"));
        view.add(std::move(arrange));
        MenuAction panes;
        panes.label   = "Panes";
        panes.cascade = true;
        panes.submenu.push_back(split_only(command("Close Pane", "view.close_split")));
        panes.submenu.push_back(split_only(command("Equalize Pane Sizes", "view.equalize_splits")));
        panes.submenu.push_back(split_only(command("Reset All Splits", "view.reset_splits")));
        view.add(std::move(panes));
        if (window_command("figure.move_to_window"))
            view.add(figure_command("Move Figure to Window", "figure.move_to_window"));
    }
    view.add_separator();
    // One checkable item per panel. The registry panels (Inspector, Timeline,
    // Plugins, Topics, Settings) are appended after these by
    // MenuBar::bind_panel_registry (or add_core_panel_menu on the fallback path)
    // with their nav-rail icons; the items below are views that are not panels.
    view.add(make_toggle_action(
        "Navigation Rail",
        [imgui]() { return imgui->show_nav_rail_; },
        [imgui]() { imgui->set_nav_rail_visible(!imgui->show_nav_rail_); },
        Icon::Menu));
    view.add(make_toggle_action(
        "Data Editor",
        [imgui, panel_visible]()
        {
            return panel_visible("core.inspector")
                   && imgui->active_section_ == spectra::ImGuiIntegration::Section::DataEditor;
        },
        [imgui, panel_visible, hooks]()
        {
            const bool showing =
                panel_visible("core.inspector")
                && imgui->active_section_ == spectra::ImGuiIntegration::Section::DataEditor;
            if (!showing)
                imgui->active_section_ = spectra::ImGuiIntegration::Section::DataEditor;
            if (hooks.set_panel_visible)
                hooks.set_panel_visible("core.inspector", !showing);
        },
        Icon::Database));
    {
        MenuAction params = make_toggle_action(
            "Parameters",
            [imgui]()
            {
                return imgui->knob_manager_ && !imgui->knob_manager_->empty()
                       && imgui->knob_manager_->is_visible();
            },
            [imgui]()
            {
                if (imgui->knob_manager_)
                    imgui->knob_manager_->set_visible(!imgui->knob_manager_->is_visible());
            },
            Icon::Function);
        params.enabled = [imgui]()
        { return imgui->knob_manager_ && !imgui->knob_manager_->empty(); };
        view.add(std::move(params));
    }
    if (window_command("panel.reset_layout"))
        view.add(command("Reset Layout", "panel.reset_layout"));

    auto& tools = bar.menu("Tools");
    tools.add(figure_command("Screenshot (Window)...", "tools.screenshot_window"));
    tools.add_separator();
    tools.add(command("Statistics...", "data.statistics"));
    tools.add(command("Fit Curve...", "data.fit"));
    tools.add(command("Limits and Alarms...", "series.limits"));
    tools.add(command("Shift in Time...", "series.shift_in_time"));
    tools.add(command("Find Events...", "events.find"));
    tools.add(command("Marked Events", "events.marked"));
    tools.add(command("Keep Range as Event...", "events.keep_range"));
    tools.add_separator();
    {
        // Appearance (theme, palette, colour vision preview, glass) lives in
        // Settings; this opens it on that tab.
        MenuAction appearance = command("Appearance...", "panel.open_appearance");
        appearance.icon       = static_cast<uint16_t>(Icon::Palette);
        tools.add(std::move(appearance));
    }
    {
        MenuAction settings = command("Settings...", "panel.open_settings");
        settings.icon       = static_cast<uint16_t>(Icon::Settings);
        tools.add(std::move(settings));
    }
    tools.add(command("Command Palette", "app.command_palette"));

    auto& plot = bar.menu("Plot");
    add_plot_as_section(plot, imgui);
    plot.add_separator();
    plot.add(command("Y = 0 Line", "plot.hline_zero"));
    plot.add(command("X = 0 Line", "plot.vline_zero"));
    plot.add_separator();
    plot.add(command("Horizontal Line...", "plot.hline"));
    plot.add(command("Vertical Line...", "plot.vline"));
    plot.add(command("Plot Function...", "plot.function"));

    // Built when drawn: they follow the current figure and selection.
    bar.menu("Axes").set_item_source([imgui]() { return imgui->axes_menu_items(); });
    bar.menu("Transforms").set_item_source([imgui]() { return imgui->transforms_menu_items(); });

    add_help_items(bar.menu("Help"),
                   registry,
                   {.app_items = {command_menu_item("Check for Updates",
                                                    "help.check_updates",
                                                    registry,
                                                    static_cast<uint16_t>(Icon::Refresh))}});
}

// Plot > Line / Scatter / Bar / Histogram / States (S2-38): act on the selected
// series (or the only one of the current plot), like the Transforms menu;
// greyed out with the reason while there is nothing to act on.
void SpectraAppShell::add_plot_as_section(Menu& plot, spectra::ImGuiIntegration* imgui)
{
    static constexpr std::pair<spectra::PlotKind, Icon> ITEMS[] = {
        {spectra::PlotKind::Line, Icon::ChartLine},
        {spectra::PlotKind::Scatter, Icon::ScatterChart},
        {spectra::PlotKind::Bar, Icon::BarChart},
        {spectra::PlotKind::Histogram, Icon::BarChart},
        {spectra::PlotKind::States, Icon::List},
    };
    MenuAction section;
    section.label           = "Plot Selected Series As";
    section.section_heading = true;
    MenuAction applies;
    applies.label         = "Applies to";
    applies.dynamic_label = [imgui]() { return imgui->plot_as_applies_to(); };
    applies.enabled       = []() { return false; };
    section.submenu.push_back(std::move(applies));
    for (const auto& item : ITEMS)
    {
        const spectra::PlotKind kind = item.first;
        MenuAction              action;
        action.label      = spectra::plot_kind_name(kind);
        action.command_id = spectra::plot_as_command_id(kind);
        action.icon       = static_cast<uint16_t>(item.second);
        action.on_click   = [imgui, id = action.command_id]()
        {
            if (imgui->command_registry_)
                imgui->command_registry_->execute(id);
        };
        action.enabled = [imgui, kind]() { return imgui->plot_as_menu_reason(kind).empty(); };
        action.tooltip = [imgui, kind]() { return imgui->plot_as_menu_reason(kind); };
        section.submenu.push_back(std::move(action));
    }
    plot.add(std::move(section));
}

const std::vector<SpectraAppShell::CorePanelEntry>& SpectraAppShell::core_panels()
{
    static const std::vector<CorePanelEntry> panels = {
        {"core.data", "Data", Icon::Database},
        {"core.inspector", "Inspector", Icon::Axes},
        {"core.timeline", "Timeline", Icon::Timeline},
        {"core.plugins", "Plugins", Icon::Wrench},
        {"core.topics", "Topics", Icon::Broadcast},
        {"core.logs", "Log Browser", Icon::FolderOpen},
        {"core.table", "Data Table", Icon::Table},
        {"core.settings", "Settings", Icon::Settings},
    };
    return panels;
}

void SpectraAppShell::add_core_panel_menu(MenuBar&                   bar,
                                          spectra::ImGuiIntegration* imgui,
                                          const PanelMenuHooks&      hooks)
{
    // Same shape as MenuBar::bind_panel_registry builds from the shell's
    // PanelRegistry: a "Panels" submenu (flattened into its own section when
    // drawn) with one checkable item per core panel.
    Menu& view = bar.menu("View");
    view.remove_submenu("Panels");

    MenuAction panels_action;
    panels_action.label   = "Panels";
    panels_action.cascade = true;   // as bind_panel_registry with panel_menu_hooks()
    for (const CorePanelEntry& entry : core_panels())
    {
        const std::string id = entry.id;
        MenuAction        item;
        item.label      = entry.title;
        item.icon       = static_cast<uint16_t>(entry.icon);
        item.command_id = panel_command_id(id);
        if (hooks.is_visible)
            item.checked = [is_visible = hooks.is_visible, id]() { return is_visible(id); };
        if (hooks.toggle)
        {
            item.on_click = [toggle = hooks.toggle, id]() { toggle(id); };
        }
        else
        {
            item.on_click = [imgui, cmd = item.command_id]()
            {
                if (imgui && imgui->command_registry_)
                    imgui->command_registry_->execute(cmd);
            };
        }
        panels_action.submenu.push_back(std::move(item));
    }
    view.add(std::move(panels_action));
}

void SpectraAppShell::sync_file_menu()
{
    if (!imgui_ || !menus_populated_)
        return;
    sync_plugin_export_menu(menu_bar_, imgui_);
    if (const uint64_t now = imgui_->recent().revision(); now != recent_menu_revision_)
    {
        sync_recent_layouts_menu(menu_bar_, imgui_);
        recent_menu_revision_ = now;
    }
}

void SpectraAppShell::sync_recent_layouts_menu(MenuBar& bar, spectra::ImGuiIntegration* imgui)
{
    if (!imgui || !bar.has_menu("File"))
        return;
    spectra::LayoutSession*               session = imgui->layout_session();
    spectra::ui::settings::SettingsStore* store   = imgui->settings_store();

    // The start page's list: recent data files, then .spectra workspaces and
    // layouts (opened, saved or restored).
    const std::vector<spectra::WelcomeRecentItem> recent = imgui->recent().items();

    std::vector<MenuAction> items;
    if (recent.empty())
    {
        items.push_back({.label = "No Recent Files", .enabled = []() { return false; }});
    }
    else
    {
        for (const auto& item : recent)
        {
            const std::string path = item.path;
            // Deferred: opening edits the recent lists this menu is built from.
            std::function<void()> open =
                item.layout && session
                    ? std::function<void()>([session, path]() { session->request_open(path); })
                    : std::function<void()>([imgui, path]() { imgui->request_open_path(path); });
            items.push_back(
                {.label    = item.name,
                 .shortcut = item.folder,
                 .icon     = static_cast<uint16_t>(item.layout ? Icon::Layout : Icon::FileText),
                 .on_click = std::move(open)});
        }
        items.push_back({.separator = true});
        items.push_back({.label    = "Clear Recent",
                         .on_click = [session, store]()
                         {
                             if (session)
                                 session->recent().clear();
                             if (store)
                                 store->clear_recent_files();
                         }});
    }

    for (auto& action : bar.menu("File").items_mut())
    {
        if (action.label == RECENT_LAYOUTS_MENU)
        {
            action.submenu = std::move(items);
            break;
        }
    }
}

void SpectraAppShell::sync_recent_file_commands(spectra::CommandRegistry&  registry,
                                                spectra::ImGuiIntegration* imgui)
{
    spectra::LayoutSession* session = imgui ? imgui->layout_session() : nullptr;
    const std::vector<spectra::WelcomeRecentItem> recent =
        imgui ? imgui->recent().items() : std::vector<spectra::WelcomeRecentItem>{};

    size_t i = 0;
    for (; i < recent.size(); ++i)
    {
        const auto&       item = recent[i];
        const std::string path = item.path;
        // Deferred, as in the menu: opening edits the recent lists.
        std::function<void()> open =
            item.layout && session
                ? std::function<void()>([session, path]() { session->request_open(path); })
                : std::function<void()>([imgui, path]() { imgui->request_open_path(path); });
        registry.register_command(
            RECENT_FILE_COMMAND_PREFIX + std::to_string(i),
            "Open Recent: " + item.name,
            std::move(open),
            "",
            "File",
            static_cast<uint16_t>(item.layout ? Icon::Layout : Icon::FileText));
    }
    // Drop the ones past the end of a shorter list.
    for (;; ++i)
    {
        const std::string id = RECENT_FILE_COMMAND_PREFIX + std::to_string(i);
        if (!registry.find(id))
            break;
        registry.unregister_command(id);
    }
}

void SpectraAppShell::sync_plugin_export_menu(MenuBar& bar, spectra::ImGuiIntegration* imgui)
{
    if (!imgui)
        return;

    auto& file = bar.menu("File");
    file.remove_submenu("##plugin_exports");

    // Plugin formats go at the end of File > Export (or, in a File menu
    // without one, into their own section).
    MenuAction* export_menu = nullptr;
    for (auto& action : file.items_mut())
    {
        if (action.label == EXPORT_MENU)
            export_menu = &action;
    }
    if (export_menu)
    {
        auto& sub = export_menu->submenu;
        sub.erase(std::remove_if(sub.begin(),
                                 sub.end(),
                                 [](const MenuAction& a) {
                                     return a.label == "##plugin_exports"
                                            || a.command_id.rfind("file.export_plugin.", 0) == 0;
                                 }),
                  sub.end());
    }
    if (!imgui->export_format_registry_)
        return;

    const auto formats = imgui->export_format_registry_->available_formats();
    if (formats.empty())
        return;

    std::vector<MenuAction> plugin_items;
    for (const auto& fmt : formats)
    {
        const std::string name  = fmt.name;
        const std::string label = export_menu ? fmt.name + " (." + fmt.extension + ")..."
                                              : "Export " + fmt.name + " (." + fmt.extension + ")";
        plugin_items.push_back({.label      = label,
                                .command_id = "file.export_plugin." + name,
                                .on_click   = [imgui, name]()
                                {
                                    if (imgui->command_registry_)
                                        imgui->command_registry_->execute("file.export_plugin."
                                                                          + name);
                                }});
    }
    if (export_menu)
    {
        export_menu->submenu.push_back({.label = "##plugin_exports", .separator = true});
        for (auto& item : plugin_items)
            export_menu->submenu.push_back(std::move(item));
        return;
    }
    MenuAction plugin_parent;
    plugin_parent.label   = "##plugin_exports";
    plugin_parent.submenu = std::move(plugin_items);
    file.add(std::move(plugin_parent));
}

void SpectraAppShell::on_populate_nav_rail(NavRail& /*rail*/) {}

void SpectraAppShell::on_build_status_bar(StatusBar& /*bar*/) {}
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
