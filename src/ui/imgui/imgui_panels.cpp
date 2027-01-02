#ifdef SPECTRA_USE_IMGUI

    #include "render/vulkan/vk_backend.hpp"
    #include "imgui_integration_internal.hpp"
    #include "ui/ui_interaction_log.hpp"

    #include <array>
    #include <algorithm>
    #include <cstdint>
    #include <cstring>
    #include <format>
    #include <optional>
    #include <string_view>
    #include <unordered_map>

    #include "../data_sidebar/data_sidebar.hpp"
    #include "../logs/log_browser_panel.hpp"
    #include "../topics/topics_panel.hpp"
    #include "ui/app/zoom_level.hpp"
    #include "ui/commands/welcome_actions.hpp"
    #include "ui/docking/dock_arrange.hpp"
    #include "ui/figures/empty_axes_hint.hpp"
    #include "ui/figures/subplot_ops.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/imgui/field_focus.hpp"
    #include "ui/input/axes_selection.hpp"
    #include "ui/input/tool_hints.hpp"
    #include "ui/overlay/axis_readout.hpp"
    #include "ui/overlay/live_status.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/readout_format.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/shell/status_bar.hpp"
    #include "ui/theme/glass_draw.hpp"

namespace spectra
{

void ImGuiIntegration::draw_canvas(Figure& figure)
{
    if (app_shell_)
    {
        app_shell_->ensure_initialized();
        app_shell_->set_current_figure(&figure);
        app_shell_->spectra_canvas_host().draw();
        return;
    }
    draw_canvas_content(figure);
}

void ImGuiIntegration::draw_empty_axes_hints(Figure& figure)
{
    if (!layout_manager_)
        return;
    std::vector<const AxesBase*> empty_axes;
    for (const auto& ax : figure.axes())
        if (ax && axes_shows_empty_hint(*ax))
            empty_axes.push_back(ax.get());
    for (const auto& ax : figure.all_axes())
        if (ax && axes_shows_empty_hint(*ax))
            empty_axes.push_back(ax.get());
    if (empty_axes.empty())
        return;

    const Rect        area         = ui::figure_area(&figure);
    const bool        has_open_cmd = command_registry_ && command_registry_->find("file.open");
    const std::string shortcut =
        welcome_command_shortcut(command_registry_, shortcut_manager_, "file.open");
    const std::string data_shortcut =
        welcome_command_shortcut(command_registry_, shortcut_manager_, "panel.toggle_data");
    // Every way to get data into the plot, in one sentence.
    std::string subtitle = "Drag a field from the Data Sidebar";
    if (!data_shortcut.empty())
        subtitle += " (" + data_shortcut + ")";
    subtitle += ", drop a file, or open one";
    if (!shortcut.empty())
        subtitle += " (" + shortcut + ")";

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoBringToFrontOnFocus
        | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollWithMouse;
    // While something is dragged the hint must not take the drop: the canvas
    // drop target underneath covers the whole axes, hint included.
    if (ImGui::IsDragDropActive())
        flags |= ImGuiWindowFlags_NoInputs;
    const std::array<ui::widgets::EmptyStateAction, 1> actions{{
        {.label = "Open File\xE2\x80\xA6", .id = "open_file", .primary = false},
    }};

    const float s = ui::overlay_scale();
    for (size_t i = 0; i < empty_axes.size(); ++i)
    {
        const Rect& vp    = empty_axes[i]->viewport();
        const float mid_x = vp.x + vp.w * 0.5f;
        const float mid_y = vp.y + vp.h * 0.5f;
        if (mid_x < area.x || mid_x > area.x + area.w || mid_y < area.y || mid_y > area.y + area.h)
            continue;   // scrolled out of view
        // Wide enough for the subtitle in one line, up to the usual width; tall
        // enough for icon, title, two subtitle lines and the button.
        const float text_w  = ImGui::CalcTextSize(subtitle.c_str()).x + ui::tokens::SPACE_2 * s;
        const float block_w = std::min({ui::tokens::EMPTY_STATE_MAX_WIDTH * s,
                                        vp.w - 32.0f * s,
                                        std::max(220.0f * s, text_w)});
        const float line_h  = ImGui::GetTextLineHeightWithSpacing();
        // The subtitle wraps in a narrow pane: measure it at the block width
        // so the button is dropped instead of drawn cut off.
        const float subtitle_h =
            ImGui::CalcTextSize(subtitle.c_str(), nullptr, false, std::max(block_w, 1.0f)).y;
        // Height of empty_state() with its button: measured when it was last
        // drawn at this width (an estimate for the first frame).
        thread_local std::unordered_map<int, float> measured_h;
        const int                                   width_key = static_cast<int>(block_w);
        const float button_h = ImGui::GetFrameHeight() + ui::tokens::SPACE_2 * s
                               + 2.0f * ImGui::GetStyle().ItemSpacing.y;
        const auto  known  = measured_h.find(width_key);
        const float full_h = known != measured_h.end()
                                 ? known->second
                                 : ui::tokens::EMPTY_STATE_ICON_SIZE * s + 2.0f * line_h
                                       + subtitle_h + button_h + 3.0f * ui::tokens::SPACE_2 * s;
        // A short or narrow axes (e.g. a split pane) drops the button rather
        // than drawing it cut off; the subtitle still says how to add data.
        const float button_w =
            ImGui::CalcTextSize(actions[0].label).x + 2.0f * ui::tokens::SPACE_4 * s;
        const float room_h      = vp.h - 16.0f * s;
        const bool  with_button = full_h <= room_h && button_w <= block_w;
        const float block_h     = std::min(room_h, with_button ? full_h : full_h - button_h);
        ImGui::SetNextWindowPos(
            ImVec2(std::floor(mid_x - block_w * 0.5f), std::floor(mid_y - block_h * 0.5f)));
        ImGui::SetNextWindowSize(ImVec2(block_w, block_h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        // Unique per figure: split panes show the hints of several figures.
        const std::string name = "##empty_axes_hint"
                                 + std::to_string(reinterpret_cast<uintptr_t>(&figure)) + "_"
                                 + std::to_string(i);
        int clicked = -1;
        if (ImGui::Begin(name.c_str(), nullptr, flags))
            clicked = ui::widgets::empty_state(
                ui::Icon::FileText,
                "No data yet",
                subtitle.c_str(),
                with_button ? std::span<const ui::widgets::EmptyStateAction>(actions)
                            : std::span<const ui::widgets::EmptyStateAction>());
        measured_h[width_key] = ImGui::GetCursorPosY() + (with_button ? 0.0f : button_h);
        ui::clip_current_window(area);
        ImGui::End();
        ImGui::PopStyleVar(2);
        if (clicked == 0)
            run_welcome_action(has_open_cmd ? std::string("file.open")
                                            : std::string(WELCOME_OPEN_FILE_ID));
    }
}

void ImGuiIntegration::draw_canvas_content(Figure& figure)
{
    if (!layout_manager_)
        return;

    Rect bounds = layout_manager_->canvas_rect();

    // Canvas is primarily handled by the Vulkan renderer
    // We just set up the viewport here for ImGui coordination
    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));

    // Show welcome screen only when figure has no axes at all (truly blank).
    // A figure created via "New Figure" gets default axes, so it shows the
    // normal empty plot grid instead of the welcome page.
    bool has_any_axes = !figure.axes().empty() || !figure.all_axes().empty();

    if (!has_any_axes)
    {
        ImGuiWindowFlags empty_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings
            | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing;

        ui::Color welcome_bg =
            theme_mgr_ ? theme_mgr_->glass_resolved_plot_background() : theme_colors().bg_canvas;
        ImGui::PushStyleColor(ImGuiCol_WindowBg,
                              ImVec4(welcome_bg.r, welcome_bg.g, welcome_bg.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));

        if (ImGui::Begin("##canvas_welcome", nullptr, empty_flags))
        {
            const auto& colors = theme_colors();
            float       cx     = bounds.x + bounds.w * 0.5f;
            float       cy     = bounds.y + bounds.h * 0.5f;
            const float scale  = theme_mgr_ ? theme_mgr_->ui_scale() : 1.0f;

            // Title
            ImGui::PushFont(font_title_);
            const char* title    = "Welcome to Spectra";
            ImVec2      title_sz = ImGui::CalcTextSize(title);
            ImGui::SetCursorScreenPos(ImVec2(cx - title_sz.x * 0.5f, cy - 60.0f * scale));
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 0.9f));
            ImGui::TextUnformatted(title);
            ImGui::PopStyleColor();
            ImGui::PopFont();

            // Subtitle
            ImGui::PushFont(font_heading_);
            const char* subtitle    = "Drop a data file or use the command palette to get started";
            ImVec2      subtitle_sz = ImGui::CalcTextSize(subtitle);
            ImGui::SetCursorScreenPos(ImVec2(cx - subtitle_sz.x * 0.5f, cy - 28.0f * scale));
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_tertiary.r,
                                         colors.text_tertiary.g,
                                         colors.text_tertiary.b,
                                         0.7f));
            ImGui::TextUnformatted(subtitle);
            ImGui::PopStyleColor();
            ImGui::PopFont();

            // Action buttons
            float btn_w       = 140.0f * scale;
            float btn_h       = 32.0f * scale;
            float btn_spacing = ui::tokens::SPACE_3 * scale;
            float total_w     = btn_w * 3.0f + btn_spacing * 2.0f;
            float btn_y       = cy + 10.0f * scale;

            ImGui::PushFont(font_heading_);

            // Button style: accent-tinted with rounded corners
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_MD * scale);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.15f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.30f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                  ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.45f));
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f));

            // Open Table button — triggers the native file dialog
            ImGui::SetCursorScreenPos(ImVec2(cx - total_w * 0.5f, btn_y));
            if (ImGui::Button("Open Table", ImVec2(btn_w, btn_h)))
            {
                pending_open_csv_ = true;
            }

            // New Plot button — adds default axes to this figure, dismissing welcome screen
            ImGui::SetCursorScreenPos(ImVec2(cx - total_w * 0.5f + btn_w + btn_spacing, btn_y));
            if (ImGui::Button("New Plot", ImVec2(btn_w, btn_h)))
            {
                first_plot_or_new(undo_manager_, figure);
            }

            // Command Palette button
            ImGui::SetCursorScreenPos(
                ImVec2(cx - total_w * 0.5f + (btn_w + btn_spacing) * 2.0f, btn_y));
            if (ImGui::Button("Commands", ImVec2(btn_w, btn_h)))
            {
                if (command_registry_)
                    command_registry_->execute("app.command_palette");
            }

            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar();
            ImGui::PopFont();

            // Keyboard hint
            ImGui::PushFont(font_body_);
            const char* hint =
                "Ctrl+K  Command Palette  |  Ctrl+T  New Figure  |  Ctrl+O  Open  |  Ctrl+S  Save";
            ImVec2 hint_sz = ImGui::CalcTextSize(hint);
            ImGui::SetCursorScreenPos(ImVec2(cx - hint_sz.x * 0.5f, btn_y + btn_h + 24.0f * scale));
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_tertiary.r,
                                         colors.text_tertiary.g,
                                         colors.text_tertiary.b,
                                         0.5f));
            ImGui::TextUnformatted(hint);
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        ImGui::End();
        ImGui::PopStyleColor(2);
        return;
    }

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                             | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoInputs;

    // Transparent window for canvas area
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));

    // Canvas border draws into a dedicated overlay window so it respects
    // ImGui z-ordering and renders behind menus/popups.
    ImDrawList* dl = nullptr;
    {
        ImGui::SetNextWindowPos(ImVec2(bounds.x - 8.0f, bounds.y - 8.0f));
        ImGui::SetNextWindowSize(ImVec2(bounds.w + 16.0f, bounds.h + 16.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGuiWindowFlags border_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus
            | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
            | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##canvas_border", nullptr, border_flags))
            dl = ImGui::GetWindowDrawList();
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    if (ImGui::Begin("##canvas", nullptr, flags))
    {
        // Canvas content is rendered by Vulkan, not ImGui
        // This window is just for input handling coordination
    }
    ImGui::End();
    ImGui::PopStyleColor(2);

    // "Drop a file here" over axes without series (ImGui only, so never part of
    // exported images).
    draw_empty_axes_hints(figure);

    if (!dl)
        return;

    const float glow   = theme_mgr_ ? theme_mgr_->effective_glow_intensity() : 0.45f;
    const float master = theme_mgr_ ? theme_mgr_->glass().master_intensity : 0.65f;
    ui::glass_draw::draw_vision_canvas_frame(dl,
                                             ImVec2(bounds.x, bounds.y),
                                             ImVec2(bounds.x + bounds.w, bounds.y + bounds.h),
                                             16.0f,
                                             theme_colors(),
                                             glow,
                                             master,
                                             figure.style().background_override);

    draw_page_scrollbar(figure);
}

void ImGuiIntegration::draw_page_scrollbar(Figure& figure)
{
    const Rect bounds = ui::figure_area(&figure);
    // Draw interactive page scrollbar when subplots overflow the visible canvas area
    if (figure.needs_scroll(bounds.h))
    {
        float content_h  = figure.content_height();
        float scroll_off = figure.scroll_offset_y();
        float max_scroll = std::max(0.0f, content_h - bounds.h);

        constexpr float SCROLLBAR_WIDTH = LayoutManager::PAGE_SCROLLBAR_WIDTH;
        constexpr float SCROLLBAR_PAD   = LayoutManager::PAGE_SCROLLBAR_PAD;
        constexpr float MIN_THUMB_H     = 20.0f;

        float sb_x = bounds.x + bounds.w - SCROLLBAR_WIDTH - SCROLLBAR_PAD;
        float sb_y = bounds.y + SCROLLBAR_PAD;
        float sb_h = bounds.h - SCROLLBAR_PAD * 2.0f;

        // Thumb size proportional to visible/total ratio
        float ratio   = bounds.h / content_h;
        float thumb_h = std::max(MIN_THUMB_H, sb_h * ratio);
        float track_h = sb_h - thumb_h;
        float thumb_y = sb_y + (max_scroll > 0.0f ? (scroll_off / max_scroll) * track_h : 0.0f);

        // Interactive scrollbar: invisible window over the scrollbar track
        ImGui::SetNextWindowPos(ImVec2(sb_x, sb_y));
        ImGui::SetNextWindowSize(ImVec2(SCROLLBAR_WIDTH, sb_h));
        ImGuiWindowFlags sb_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
            | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        // Unique per figure: each pane of a split view scrolls its own.
        const std::string name =
            "##page_scrollbar" + std::to_string(reinterpret_cast<uintptr_t>(&figure));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        if (ImGui::Begin(name.c_str(), nullptr, sb_flags))
        {
            ImGui::SetCursorScreenPos(ImVec2(sb_x, sb_y));
            ImGui::InvisibleButton("##sb_track", ImVec2(SCROLLBAR_WIDTH, sb_h));
            bool track_hovered = ImGui::IsItemHovered();
            bool track_active  = ImGui::IsItemActive();

            if (track_active && max_scroll > 0.0f)
            {
                float mouse_y    = ImGui::GetIO().MousePos.y;
                float rel        = (mouse_y - sb_y - thumb_h * 0.5f) / track_h;
                rel              = std::clamp(rel, 0.0f, 1.0f);
                float new_scroll = rel * max_scroll;
                figure.set_scroll_offset_y(new_scroll);
                scroll_off = new_scroll;
                thumb_y    = sb_y + rel * track_h;
            }
            else if (track_hovered)
            {
                scroll_page(figure, bounds.h, -ImGui::GetIO().MouseWheel * PAGE_WHEEL_STEP);
            }

            // Determine thumb visual state
            bool thumb_hovered = track_hovered && ImGui::GetIO().MousePos.y >= thumb_y
                                 && ImGui::GetIO().MousePos.y <= thumb_y + thumb_h;

            ImDrawList* dl = ui::canvas_overlay_draw_list();

            // Track background
            auto  bg        = theme_colors().bg_elevated;
            ImU32 track_col = IM_COL32(static_cast<uint8_t>(bg.r * 255),
                                       static_cast<uint8_t>(bg.g * 255),
                                       static_cast<uint8_t>(bg.b * 255),
                                       100);
            dl->AddRectFilled(ImVec2(sb_x, sb_y),
                              ImVec2(sb_x + SCROLLBAR_WIDTH, sb_y + sb_h),
                              track_col,
                              SCROLLBAR_WIDTH * 0.5f);

            // Thumb with hover/active highlight
            auto    accent    = theme_colors().accent;
            uint8_t alpha     = track_active ? 240 : (thumb_hovered ? 210 : 180);
            ImU32   thumb_col = IM_COL32(static_cast<uint8_t>(accent.r * 255),
                                       static_cast<uint8_t>(accent.g * 255),
                                       static_cast<uint8_t>(accent.b * 255),
                                       alpha);
            dl->AddRectFilled(ImVec2(sb_x, thumb_y),
                              ImVec2(sb_x + SCROLLBAR_WIDTH, thumb_y + thumb_h),
                              thumb_col,
                              SCROLLBAR_WIDTH * 0.5f);
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
}

void ImGuiIntegration::draw_inspector(Figure& figure)
{
    if (!layout_manager_)
        return;

    Rect bounds = layout_manager_->inspector_rect();
    if (bounds.w < 1.0f)
        return;   // Fully collapsed

    // Draw resize handle as a separate invisible window so it extends outside the inspector
    {
        float handle_w = LayoutManager::RESIZE_HANDLE_WIDTH * layout_manager_->ui_scale();
        float handle_x = bounds.x - handle_w * 0.5f;
        ImGui::SetNextWindowPos(ImVec2(handle_x, bounds.y));
        ImGui::SetNextWindowSize(ImVec2(handle_w, bounds.h));
        ImGuiWindowFlags handle_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        if (ImGui::Begin("##inspector_resize_handle", nullptr, handle_flags))
        {
            ImGui::SetCursorScreenPos(ImVec2(handle_x, bounds.y));
            ImGui::InvisibleButton("##resize_grip", ImVec2(handle_w, bounds.h));
            bool hovered = ImGui::IsItemHovered();
            bool active  = ImGui::IsItemActive();
            layout_manager_->set_inspector_resize_hovered(hovered);

            if (hovered || active)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            }
            if (ImGui::IsItemClicked())
            {
                layout_manager_->set_inspector_resize_active(true);
            }
            if (active)
            {
                float right_edge = bounds.x + bounds.w;
                float new_width  = right_edge - ImGui::GetIO().MousePos.x;
                // The saved width is unscaled; the drawn width follows the UI scale.
                layout_manager_->set_inspector_width(new_width / layout_manager_->ui_scale());
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                layout_manager_->set_inspector_resize_active(false);
            }

            // Visual resize indicator line
            if (hovered || active)
            {
                ImDrawList* dl       = ImGui::GetWindowDrawList();
                float       line_x   = bounds.x;
                auto        accent   = theme_colors().accent;
                ImU32       line_col = active ? IM_COL32(uint8_t(accent.r * 255),
                                                   uint8_t(accent.g * 255),
                                                   uint8_t(accent.b * 255),
                                                   255)
                                              : IM_COL32(uint8_t(accent.r * 255),
                                                   uint8_t(accent.g * 255),
                                                   uint8_t(accent.b * 255),
                                                   120);
                dl->AddLine(ImVec2(line_x, bounds.y),
                            ImVec2(line_x, bounds.y + bounds.h),
                            line_col,
                            active ? 3.0f : 2.0f);
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    // Inspector panel itself
    const float scale = layout_manager_->ui_scale();
    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                             | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(
        ImGuiStyleVar_WindowPadding,
        ImVec2((ui::tokens::PANEL_PADDING + 4.0f) * scale, ui::tokens::PANEL_PADDING * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));   // Inner hairline drawn manually

    if (ImGui::Begin("##inspector", nullptr, flags))
    {
        // Floating surface depth cue: soft shadow gradient on left edge
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();

            // Multi-layer soft shadow (simulates elevation from canvas)
            float shadow_spread = ui::tokens::ELEVATION_2_SPREAD;
            for (int i = 0; i < 4; ++i)
            {
                float t     = static_cast<float>(i) / 4.0f;
                float alpha = 0.12f * (1.0f - t);
                float off   = shadow_spread * t;
                dl->AddRectFilled(ImVec2(bounds.x - off - 1.0f, bounds.y),
                                  ImVec2(bounds.x, bounds.y + bounds.h),
                                  IM_COL32(0, 0, 0, static_cast<int>(alpha * 255)));
            }

            // Crisp material edge: hairline border on left
            dl->AddLine(ImVec2(bounds.x, bounds.y),
                        ImVec2(bounds.x, bounds.y + bounds.h),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(theme_colors().border_subtle.r,
                                                              theme_colors().border_subtle.g,
                                                              theme_colors().border_subtle.b,
                                                              0.50f)),
                        1.0f);
        }

        // ── Panel eyebrow header ──
        {
            const auto& colors = theme_colors();
            ImGui::PushFont(font_heading_);
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_tertiary.r,
                                         colors.text_tertiary.g,
                                         colors.text_tertiary.b,
                                         1.0f));
            ImGui::TextUnformatted("INSPECTOR");
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, 6.0f * scale));
        }

        // ── Inspector tab bar (segmented control) ──
        {
            const auto& colors  = theme_colors();
            float       avail_w = ImGui::GetContentRegionAvail().x;

            struct TabDef
            {
                const char* label;
                ui::Icon    icon;
                Section     section;
            };
            TabDef tabs[] = {
                {"Figure", ui::Icon::ChartLine, Section::Figure},
                {"Series", ui::Icon::Palette, Section::Series},
                {"Axes", ui::Icon::Axes, Section::Axes},
                {"Data", ui::Icon::Database, Section::DataEditor},
            };
            constexpr int tab_count = 4;

            const float track_pad = ui::tokens::SEGMENT_TRACK_PAD * scale;
            const float track_h   = ui::tokens::SEGMENT_TAB_H * scale;
            const float tab_w     = std::floor((avail_w - track_pad * 2.0f) / tab_count);

            ImVec2      track_min = ImGui::GetCursorScreenPos();
            ImVec2      track_max = ImVec2(track_min.x + avail_w, track_min.y + track_h);
            ImDrawList* dl        = ImGui::GetWindowDrawList();

            // Recessed track background — establishes the segmented control surface.
            dl->AddRectFilled(
                track_min,
                track_max,
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(colors.bg_primary.r, colors.bg_primary.g, colors.bg_primary.b, 0.55f)),
                ui::tokens::RADIUS_MD * scale);
            dl->AddRect(track_min,
                        track_max,
                        ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_subtle.r,
                                                              colors.border_subtle.g,
                                                              colors.border_subtle.b,
                                                              0.45f)),
                        ui::tokens::RADIUS_MD * scale);

            ImGui::PushFont(font_heading_);
            for (int i = 0; i < tab_count; ++i)
            {
                bool   is_active = (active_section_ == tabs[i].section);
                float  seg_x     = track_min.x + track_pad + tab_w * static_cast<float>(i);
                ImVec2 seg_min(seg_x, track_min.y + track_pad);
                ImVec2 seg_max(seg_x + tab_w, track_max.y - track_pad);

                ImGui::SetCursorScreenPos(seg_min);
                const std::string btn_id = std::format("##insp_tab_{}", i);
                if (ImGui::InvisibleButton(btn_id.c_str(),
                                           ImVec2(tab_w, seg_max.y - seg_min.y),
                                           ImGuiButtonFlags_EnableNav))
                {
                    active_section_ = tabs[i].section;
                }
                bool hovered = ImGui::IsItemHovered();

                // Active segment: High Contrast uses solid accent fill + inverse text;
                // other themes use raised accent-tinted pill with high-contrast label.
                const bool is_hc =
                    (theme_mgr_ && theme_mgr_->current_theme_name() == "high_contrast");
                if (is_active)
                {
                    dl->AddRectFilled(seg_min,
                                      seg_max,
                                      ImGui::ColorConvertFloat4ToU32(ImVec4(colors.accent.r,
                                                                            colors.accent.g,
                                                                            colors.accent.b,
                                                                            is_hc ? 1.0f : 0.22f)),
                                      ui::tokens::RADIUS_SM * scale);
                    dl->AddRect(
                        seg_min,
                        seg_max,
                        ImGui::ColorConvertFloat4ToU32(
                            ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.75f)),
                        ui::tokens::RADIUS_SM * scale,
                        0,
                        is_hc ? 2.0f : 1.0f);
                }
                else if (hovered)
                {
                    dl->AddRectFilled(seg_min,
                                      seg_max,
                                      ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_secondary.r,
                                                                            colors.text_secondary.g,
                                                                            colors.text_secondary.b,
                                                                            0.10f)),
                                      ui::tokens::RADIUS_SM * scale);
                }

                // Centered label.
                ImVec4 txt = is_active ? (is_hc ? ImVec4(colors.text_inverse.r,
                                                         colors.text_inverse.g,
                                                         colors.text_inverse.b,
                                                         1.0f)
                                                : ImVec4(colors.accent_hover.r,
                                                         colors.accent_hover.g,
                                                         colors.accent_hover.b,
                                                         1.0f))
                                       : ImVec4(colors.text_secondary.r,
                                                colors.text_secondary.g,
                                                colors.text_secondary.b,
                                                hovered ? 1.0f : 0.85f);
                ImVec2 tsz = ImGui::CalcTextSize(tabs[i].label);
                dl->AddText(ImVec2(seg_x + (tab_w - tsz.x) * 0.5f,
                                   seg_min.y + (seg_max.y - seg_min.y - tsz.y) * 0.5f),
                            ImGui::ColorConvertFloat4ToU32(txt),
                            tabs[i].label);
            }
            ImGui::PopFont();

            ImGui::SetCursorScreenPos(ImVec2(track_min.x, track_max.y));
            ImGui::Dummy(ImVec2(0, ui::tokens::SPACE_3 * scale));
        }

        // Scrollable content area
        ImGui::BeginChild("##inspector_content",
                          ImVec2(0, 0),
                          ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_NoBackground);

        if (panel_open_ || panel_anim_ > 0.01f)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panel_anim_);

            // Clear stale selection when switching to a different figure/tab
            if (selection_ctx_.type == ui::SelectionType::Series
                && selection_ctx_.figure != &figure)
            {
                selection_ctx_.clear();
            }

            // Update selection context based on active nav rail section.
            // When the Series section is active and the user has drilled into
            // a specific series, preserve that selection so the properties
            // panel stays visible. Switching to any other section always
            // overrides the selection.
            if (active_section_ == Section::DataEditor)
            {
                // Data editor mode: draw tabular data view instead of inspector
                data_editor_.set_undo_manager(undo_manager_);
                data_editor_.set_on_history(
                    [this](bool redo)
                    {
                        if (command_registry_)
                            command_registry_->execute(redo ? "edit.redo" : "edit.undo");
                    });
                if (data_interaction_)
                {
                    // Sync pinned/selected or hovered point -> DataEditor highlight
                    const Series* hl_series = nullptr;
                    size_t        hl_index  = 0;
                    for (const auto& m : data_interaction_->markers())
                    {
                        if (m.selected && m.series)
                        {
                            hl_series = m.series.get();
                            hl_index  = m.point_index;
                            break;
                        }
                    }
                    const bool from_tip = hl_series != nullptr;
                    if (!hl_series)
                    {
                        const auto& np = data_interaction_->nearest_point();
                        if (np.found && np.series)
                        {
                            hl_series = np.series;
                            hl_index  = np.point_index;
                        }
                    }
                    if (hl_series)
                        data_editor_.set_highlighted_point(hl_series, hl_index, from_tip);
                    data_editor_.set_on_point_selected(
                        [di = data_interaction_](const Series* s, size_t idx)
                        {
                            if (di && s)
                                di->select_point(s, idx);
                        });
                }
                data_editor_.draw(figure);
            }
            else
            {
                switch (active_section_)
                {
                    case Section::Figure:
                        selection_ctx_.select_figure(&figure);
                        break;
                    case Section::Series:
                        // Only show browser if user hasn't selected a specific series
                        if (selection_ctx_.type != ui::SelectionType::Series)
                        {
                            selection_ctx_.select_series_browser(&figure);
                        }
                        break;
                    case Section::Axes:
                        // Keep the user's axes (2D or 3D) selected; default to
                        // the first axes, and keep the slot when switching figures.
                        ui::sync_axes_section_selection(selection_ctx_, figure);
                        break;
                    case Section::DataEditor:
                        break;   // Handled above
                }

                inspector_.set_context(selection_ctx_);
                inspector_.draw(figure);

                // Read back context (inspector may change selection, e.g. clicking a series)
                selection_ctx_ = inspector_.context();

                // The palette brought the keyboard here: as with F6, the keys are the panel's.
                if (ui::take_field_focused(ui::FieldPanel::Inspector))
                    panel_keys_ = ImGui::GetCurrentWindow()->RootWindow->ID;
            }

            ImGui::PopStyleVar();
        }

        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void ImGuiIntegration::draw_inspector_toggle(const Figure& figure)
{
    if (!layout_manager_)
        return;

    Rect canvas  = layout_manager_->canvas_rect();
    bool is_open = layout_manager_->is_inspector_visible();

    // Chevron tab on the canvas/inspector seam — wide hit target, compact visual pill.
    const float ui_s           = layout_manager_->ui_scale();
    const float VIS_W          = LayoutManager::INSPECTOR_TAB_WIDTH * ui_s;
    const float VIS_H          = LayoutManager::INSPECTOR_TAB_HEIGHT * ui_s;
    const float BTN_ROUNDING   = 11.0f * ui_s;
    const float HIT_EXTRA_LEFT = 12.0f * ui_s;
    const float HIT_EXTRA_VERT = 10.0f * ui_s;
    const float hit_w          = VIS_W + HIT_EXTRA_LEFT;
    const float hit_h          = VIS_H + 2.0f * HIT_EXTRA_VERT;

    float vis_x = canvas.x + canvas.w - VIS_W;
    if (is_open)
    {
        Rect insp = layout_manager_->inspector_rect();
        vis_x     = insp.x - VIS_W;
    }
    const float vis_y = canvas.y + (canvas.h - VIS_H) * 0.5f;
    // Beside the scrollbar of a page that ends at the same edge.
    const auto scrolls_here = [&](const Figure* shown)
    {
        const Rect area = ui::figure_area(shown);
        return shown->needs_scroll(area.h) && area.x + area.w > canvas.x + canvas.w - VIS_W
               && area.y < vis_y + VIS_H && area.y + area.h > vis_y;
    };
    bool beside_scrollbar = scrolls_here(&figure);
    if (dock_system_ && dock_system_->is_split() && get_figure_ptr_)
        for (const auto& pane : dock_system_->get_pane_infos())
            if (const Figure* shown = get_figure_ptr_(pane.figure_index))
                beside_scrollbar = beside_scrollbar || scrolls_here(shown);
    if (beside_scrollbar)
        vis_x -= LayoutManager::PAGE_SCROLLBAR_WIDTH + LayoutManager::PAGE_SCROLLBAR_PAD;
    const float win_x = vis_x - HIT_EXTRA_LEFT;
    const float win_y = vis_y - HIT_EXTRA_VERT;

    ImGui::SetNextWindowPos(ImVec2(win_x, win_y));
    ImGui::SetNextWindowSize(ImVec2(hit_w, hit_h));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar
                             | ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    if (ImGui::Begin("##inspector_toggle", nullptr, flags))
    {
        ImGui::InvisibleButton("##insp_toggle_btn", ImVec2(hit_w, hit_h));
        bool hovered = ImGui::IsItemHovered();
        bool clicked = ImGui::IsItemClicked();

        if (clicked)
        {
            if (is_open)
            {
                layout_manager_->set_inspector_visible(false);
                panel_open_ = false;
            }
            else
            {
                layout_manager_->set_inspector_visible(true);
                panel_open_ = true;
            }
        }

        const auto& colors = theme_colors();
        ImDrawList* dl     = ImGui::GetWindowDrawList();

        // Chevron tab — always visible (right-edge collapse control).
        const ImDrawFlags tab_corners = ImDrawFlags_RoundCornersLeft;
        {
            const uint8_t bg_alpha = hovered ? 230 : 175;
            ImU32         bg_col   = IM_COL32(static_cast<uint8_t>(colors.bg_tertiary.r * 255),
                                    static_cast<uint8_t>(colors.bg_tertiary.g * 255),
                                    static_cast<uint8_t>(colors.bg_tertiary.b * 255),
                                    bg_alpha);
            dl->AddRectFilled(ImVec2(vis_x, vis_y),
                              ImVec2(vis_x + VIS_W, vis_y + VIS_H),
                              bg_col,
                              BTN_ROUNDING,
                              tab_corners);

            ui::Color edge = colors.accent.lerp(ui::glass_palette::kAccentMagenta, 0.30f);
            dl->AddRect(ImVec2(vis_x, vis_y),
                        ImVec2(vis_x + VIS_W, vis_y + VIS_H),
                        IM_COL32(static_cast<uint8_t>(edge.r * 255),
                                 static_cast<uint8_t>(edge.g * 255),
                                 static_cast<uint8_t>(edge.b * 255),
                                 hovered ? 210 : 120),
                        BTN_ROUNDING,
                        tab_corners,
                        (hovered ? 1.5f : 1.0f) * ui_s);
        }

        // Chevron icon centered in the tab
        ImFont* icon_font_ptr = font_icon_;
        if (icon_font_ptr)
        {
            const char* chevron =
                is_open ? ui::icon_str(ui::Icon::ChevronRight) : ui::icon_str(ui::Icon::Back);

            ImU32 icon_col =
                hovered ? ImGui::ColorConvertFloat4ToU32(
                              ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f))
                        : ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_primary.r,
                                                                colors.text_primary.g,
                                                                colors.text_primary.b,
                                                                0.72f));

            const float icon_sz = icon_font_ptr->LegacySize * 1.15f * ui_s;
            ImVec2      isz     = icon_font_ptr->CalcTextSizeA(icon_sz, FLT_MAX, 0.0f, chevron);
            const float ix      = std::floor(vis_x + (VIS_W - isz.x) * 0.5f);
            const float iy      = std::floor(vis_y + (VIS_H - icon_sz) * 0.5f);
            dl->AddText(icon_font_ptr, icon_sz, ImVec2(ix, iy), icon_col, chevron);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void ImGuiIntegration::draw_status_bar()
{
    if (!layout_manager_)
        return;

    if (app_shell_)
    {
        app_shell_->draw_status_bar();
        return;
    }

    ui::shell::StatusBar bar;
    bar.set_layout_manager(layout_manager_.get());
    populate_status_bar(bar);
    bar.draw();
}

namespace
{
// Makes the status-bar pill drawn last (its text is the last item) clickable:
// hand cursor and @p tooltip on hover; true when clicked.
bool status_pill_clicked(const char* tooltip)
{
    ImVec2      mn    = ImGui::GetItemRectMin();
    ImVec2      mx    = ImGui::GetItemRectMax();
    const float pad_h = ui::tokens::STATUS_BAR_PILL_PAD_H * ui::overlay_scale();
    const float pad_v = ui::tokens::STATUS_BAR_PILL_PAD_V * ui::overlay_scale();
    mn.x -= pad_h;
    mx.x += pad_h;
    mn.y -= pad_v;
    mx.y += pad_v;
    if (!ImGui::IsWindowHovered() || !ImGui::IsMouseHoveringRect(mn, mx))
        return false;
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ui::widgets::tooltip(tooltip);
    return ImGui::IsMouseClicked(ImGuiMouseButton_Left);
}
}   // namespace

void ImGuiIntegration::draw_tool_menu_items()
{
    struct ToolEntry
    {
        const char* label;
        ToolMode    mode;
    };
    static constexpr ToolEntry TOOLS[] = {
        {"Pan", ToolMode::Pan},
        {"Box Zoom", ToolMode::BoxZoom},
        {"Select", ToolMode::Select},
        {"Measure", ToolMode::Measure},
        {"Cursors", ToolMode::Cursors},
        {"Annotate", ToolMode::Annotate},
        {"ROI", ToolMode::ROI},
    };
    for (const auto& t : TOOLS)
    {
        const std::string key =
            menu_shortcut_text(shortcut_manager_, command_registry_, tool_command_id(t.mode));
        if (ImGui::MenuItem(t.label,
                            key.empty() ? nullptr : key.c_str(),
                            shown_tool() == t.mode,
                            ui::tool_works_in_3d(t.mode) || !only_3d_plots()))
            set_interaction_mode(t.mode);
    }
}

void ImGuiIntegration::populate_status_bar(ui::shell::StatusBar& bar)
{
    if (!layout_manager_)
        return;

    bar.clear();
    bar.set_layout_manager(layout_manager_.get());

    bar.add_segment(
        {.align   = ui::shell::StatusAlign::Left,
         .draw_fn = [this]()
         {
             const auto& colors = theme_colors();
             ImGui::PushFont(font_heading_);

             // Use the column child window's actual height, not the outer status-bar
             // rect: the bar reserves vertical WindowPadding, so the child is shorter
             // than the full bar height. Centering against the wrong (larger) height
             // pushes pills past the child's clip rect and trims their bottom edge.
             const float bar_h       = ImGui::GetWindowHeight();
             const float text_h      = ImGui::GetTextLineHeight();
             const float ui_s        = ui::overlay_scale();
             const float pill_h      = ui::tokens::STATUS_BAR_PILL_HEIGHT * ui_s;
             const float pill_pad_h  = ui::tokens::STATUS_BAR_PILL_PAD_H * ui_s;
             const float pill_pad_v  = ui::tokens::STATUS_BAR_PILL_PAD_V * ui_s;
             const float pill_radius = ui::tokens::STATUS_BAR_PILL_RADIUS * ui_s;
             const float group_gap   = ui::tokens::STATUS_BAR_GROUP_GAP * ui_s;

             float y_offset = (bar_h - pill_h) * 0.5f;
             ImGui::SetCursorPosY(y_offset + (pill_h - text_h) * 0.5f);
             // The first pill reaches this far to the left of its text.
             ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pill_pad_h);

             ImDrawList* dl = ImGui::GetWindowDrawList();

             auto draw_pill = [&](const char*      label,
                                  const ui::Color& text_col,
                                  const ui::Color& bg_col,
                                  float            bg_alpha,
                                  const ui::Color& border_col)
             {
                 ImVec2 text_sz  = ImGui::CalcTextSize(label);
                 ImVec2 cursor_p = ImGui::GetCursorScreenPos();
                 ImVec2 pill_min(cursor_p.x - pill_pad_h,
                                 cursor_p.y - (pill_h - text_h) * 0.5f - pill_pad_v);
                 ImVec2 pill_max(cursor_p.x + text_sz.x + pill_pad_h,
                                 cursor_p.y + text_h + (pill_h - text_h) * 0.5f + pill_pad_v);

                 dl->AddRectFilled(pill_min,
                                   pill_max,
                                   IM_COL32(static_cast<uint8_t>(bg_col.r * 255),
                                            static_cast<uint8_t>(bg_col.g * 255),
                                            static_cast<uint8_t>(bg_col.b * 255),
                                            static_cast<uint8_t>(bg_alpha * 255)),
                                   pill_radius);
                 dl->AddRect(pill_min,
                             pill_max,
                             IM_COL32(static_cast<uint8_t>(border_col.r * 255),
                                      static_cast<uint8_t>(border_col.g * 255),
                                      static_cast<uint8_t>(border_col.b * 255),
                                      static_cast<uint8_t>((bg_alpha * 0.60f) * 255)),
                             pill_radius,
                             0,
                             1.0f);

                 // Semantic mode colours (accent / info / warning ...) are fill
                 // tones; as text on the pill they must still reach 4.5:1 after
                 // the bar's text alpha and ~11px antialiasing (Light's accent
                 // "Pan" measured 3.2:1), so they are specified at 5.5:1.
                 const ui::Color surface =
                     bg_col.with_alpha(bg_alpha).composite_over(colors.bg_primary.with_alpha(1.0f));
                 const float     alpha      = ui::tokens::STATUS_BAR_TEXT_ALPHA;
                 constexpr float kSmallText = 5.5f;
                 float           target     = kSmallText;
                 ui::Color       ink        = ui::ensure_contrast(text_col, surface, target);
                 while (target < 21.0f
                        && ink.with_alpha(alpha).contrast_ratio_over(surface) < kSmallText)
                 {
                     target += 0.25f;
                     ink = ui::ensure_contrast(text_col, surface, target);
                 }
                 ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(ink.r, ink.g, ink.b, alpha));
                 ImGui::TextUnformatted(label);
                 ImGui::PopStyleColor();
             };

             {
                 // 3D: picked X / Y / Z.  2D: date-time aware, with the
                 // digits one pixel resolves on the hovered axes.
                 const Axes* cur_axes =
                     data_interaction_ ? data_interaction_->active_axes() : nullptr;
                 const CursorReadout* cur =
                     data_interaction_ ? &data_interaction_->last_cursor() : nullptr;
                 const Axes3D* cur_3d =
                     data_interaction_ ? data_interaction_->nearest_point().axes3d : nullptr;
                 auto              span = [](AxisLimits l) { return std::abs(l.max - l.min); };
                 const std::string cursor_buf =
                     cursor_data_3d_
                         ? ui::format_status_cursor(cursor_data_valid_,
                                                    true,
                                                    cursor_data_x_,
                                                    cursor_data_y_,
                                                    cursor_data_z_,
                                                    cur_3d ? span(cur_3d->x_limits()) : 0.0,
                                                    cur_3d ? span(cur_3d->y_limits()) : 0.0,
                                                    cur_3d ? span(cur_3d->z_limits()) : 0.0)
                         : ui::format_cursor_status(cur_axes,
                                                    cursor_data_valid_,
                                                    cursor_data_x_,
                                                    cursor_data_y_,
                                                    cur ? cur->screen_x : 0.0,
                                                    cur ? cur->screen_y : 0.0,
                                                    cur && cur->snapped);
                 draw_pill(cursor_buf.c_str(),
                           colors.text_secondary,
                           colors.bg_tertiary,
                           0.32f,
                           colors.border_subtle);
                 if (cursor_data_valid_ && status_pill_clicked("Click to copy coordinates"))
                     ImGui::SetClipboardText(cursor_buf.c_str());
             }

             ImGui::SameLine(0.0f, group_gap);
             {
                 const char* mode_label = "Navigate";
                 ui::Color   mode_color = colors.text_secondary;
                 switch (plot_is_3d() ? ToolMode::Pan : interaction_mode_)
                 {
                     case ToolMode::Pan:
                         mode_label = plot_is_3d() ? "Orbit" : "Pan";
                         mode_color = colors.accent;
                         break;
                     case ToolMode::BoxZoom:
                         mode_label = "Box Zoom";
                         mode_color = colors.warning;
                         break;
                     case ToolMode::Select:
                         mode_label = "Select";
                         mode_color = colors.info;
                         break;
                     case ToolMode::ROI:
                         mode_label = "ROI";
                         mode_color = colors.info;
                         break;
                     case ToolMode::Measure:
                         mode_label = "Measure";
                         mode_color = colors.success;
                         break;
                     case ToolMode::Cursors:
                         mode_label = "Cursors";
                         mode_color = colors.success;
                         break;
                     case ToolMode::Annotate:
                         mode_label = "Annotate";
                         mode_color = colors.accent;
                         break;
                     default:
                         break;
                 }
                 draw_pill(mode_label, mode_color, colors.bg_tertiary, 0.20f, mode_color);
                 if (status_pill_clicked("Change tool"))
                     ImGui::OpenPopup("##status_tool_menu");
                 if (ImGui::BeginPopup("##status_tool_menu"))
                 {
                     draw_tool_menu_items();
                     ImGui::EndPopup();
                 }
             }

             // Live data: "Live" while every live axes follows, else
             // "No data for N s" or "Paused · N s behind"; click toggles follow for all of them.
             if (current_figure_)
             {
                 const ui::LiveAxesStatus st = ui::live_status(*current_figure_, timeline_editor_);
                 if (st.live)
                 {
                     const std::string lbl = st.ok() ? "Live" : ui::live_pill_label(st);
                     const ui::Color&  col = st.ok() ? colors.success : colors.warning;
                     ImGui::SameLine(0.0f, group_gap);
                     draw_pill(lbl.c_str(), col, colors.bg_tertiary, 0.20f, col);
                     if (status_pill_clicked(st.following ? "Pause live follow"
                                                          : "Follow live data (End)"))
                         ui::toggle_live_follow(*current_figure_, timeline_editor_);
                 }
             }

             // Zoom: only while the view is zoomed relative to the one the plot
             // opened with; a constant "Zoom: 100%" said nothing.  Click to fit.
             // Not for live data: the fitted extent grows with every sample,
             // so the factor would only count up.
             bool zoom_fig_live = false;
             if (current_figure_)
             {
                 for (const auto& ax : current_figure_->axes())
                     zoom_fig_live = zoom_fig_live || (ax && ax->has_presented_buffer());
             }
             const std::string zoom_buf =
                 zoom_fig_live ? std::string() : zoom_chip_label(zoom_level_, zoom_level_y_);
             if (!zoom_buf.empty())
             {
                 ImGui::SameLine(0.0f, group_gap);
                 const ImVec2 pill_pos = ImGui::GetCursorScreenPos();
                 draw_pill(zoom_buf.c_str(),
                           colors.text_secondary,
                           colors.bg_tertiary,
                           0.24f,
                           colors.border_subtle);
                 const ImVec2 text_sz = ImGui::CalcTextSize(zoom_buf.c_str());
                 ImGui::SetCursorScreenPos(
                     ImVec2(pill_pos.x - pill_pad_h, pill_pos.y - pill_pad_v));
                 if (ImGui::InvisibleButton(
                         "##status_zoom_fit",
                         ImVec2(text_sz.x + pill_pad_h * 2.0f, text_h + pill_pad_v * 2.0f)))
                 {
                     if (command_registry_)
                         command_registry_->execute("view.autofit");
                 }
                 if (ImGui::IsItemHovered())
                 {
                     ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                     ui::widgets::tooltip("Zoom of the first plot relative to its first view.\n"
                                          "Click to fit the view to the data.");
                 }
             }

             ImGui::PopFont();
         }});

    // Centre: the gestures of the active tool (they have no menu item).  Only
    // the part that fits the column is shown; the full line is the tooltip.
    bar.add_segment(
        {.align   = ui::shell::StatusAlign::Center,
         .draw_fn = [this]()
         {
             if (!current_figure_)
                 return;
             const char* hint = ui::tool_status_hint(interaction_mode_, plot_is_3d());
             if (!hint || !*hint)
                 return;
             const auto& colors = theme_colors();
             ImGui::PushFont(font_heading_);
             const float     avail = ImGui::GetContentRegionAvail().x;
             const ui::Color ink   = ui::ensure_contrast(colors.text_secondary,
                                                       colors.bg_primary.with_alpha(1.0f),
                                                       5.5f);
             // Cut at a separator so no gesture is shown half.
             std::string_view           text(hint);
             constexpr std::string_view sep = "  \xC2\xB7  ";
             while (!text.empty()
                    && ImGui::CalcTextSize(text.data(), text.data() + text.size()).x > avail)
             {
                 const size_t cut = text.rfind(sep);
                 text = cut == std::string_view::npos ? std::string_view{} : text.substr(0, cut);
             }
             if (!text.empty())
             {
                 ImGui::SetCursorPosY((ImGui::GetWindowHeight() - ImGui::GetTextLineHeight())
                                      * 0.5f);
                 ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(ink.r, ink.g, ink.b, 1.0f));
                 ImGui::TextUnformatted(text.data(), text.data() + text.size());
                 ImGui::PopStyleColor();
                 if (text.size() < std::string_view(hint).size() && ImGui::IsItemHovered())
                     ui::widgets::tooltip(hint);
             }
             ImGui::PopFont();
         }});

    bar.add_segment(
        {.align   = ui::shell::StatusAlign::Right,
         .draw_fn = [this]()
         {
             const auto& colors = theme_colors();
             ImGui::PushFont(font_heading_);

             const float text_h      = ImGui::GetTextLineHeight();
             const float ui_s        = ui::overlay_scale();
             const float pill_h      = ui::tokens::STATUS_BAR_PILL_HEIGHT * ui_s;
             const float pill_radius = ui::tokens::STATUS_BAR_PILL_RADIUS * ui_s;
             // See left-segment comment: center against the actual column child
             // height, not the outer bar rect (which includes vertical padding).
             const float bar_h = ImGui::GetWindowHeight();

             // On-demand rendering makes a raw frame rate read "0 fps"; show "Idle"
             // unless frames are rendered continuously (see FpsBadgeState).
             fps_badge_.on_frame(ui::FpsBadgeState::Clock::now());
             const bool        fps_live  = fps_badge_.is_live();
             const std::string fps_buf   = fps_badge_.label();
             const float       fps_pad_h = ui::tokens::STATUS_BAR_FPS_PILL_PAD_H * ui_s;
             const float       fps_pad_v = ui::tokens::STATUS_BAR_FPS_PILL_PAD_V * ui_s;
             // The badge keeps one width for "Idle" and any "NN fps", so it
             // does not jump on each interaction (QA S4-34).
             const float fps_text_w = ImGui::CalcTextSize(fps_buf.c_str()).x;
             const float fps_slot_w =
                 std::max(fps_text_w, ImGui::CalcTextSize(ui::FpsBadgeState::kWidestLabel).x);
             const float right_w = fps_slot_w + fps_pad_h * 2.0f;
             const float right_x =
                 ImGui::GetWindowWidth() - right_w - ui::tokens::STATUS_BAR_PADDING_H * ui_s;
             const float center_end = ImGui::GetCursorPosX();
             // Not in a window screenshot: the frame rate is not part of the picture.
             const bool capturing = backend_ && backend_->has_pending_surface_capture();
             const bool show_perf = !capturing && right_x > center_end + ui::tokens::SPACE_3 * ui_s;
             if (!show_perf)
             {
                 ImGui::PopFont();
                 return;
             }

             ImGui::SameLine();
             ImGui::SetCursorPosX(right_x);
             ImGui::SetCursorPosY((bar_h - text_h) * 0.5f);

             ImDrawList* dl = ImGui::GetWindowDrawList();

             // Light chrome gets a pale success tint instead of the glass
             // palette's dark-green badge; all readouts are contrast-checked.
             // One (neutral) look in both states: a badge that turned green on
             // every pan or zoom read as flicker (QA S4-34).
             const ui::StatusPerfColors perf =
                 ui::status_perf_colors(colors,
                                        false,
                                        theme_mgr_ ? theme_mgr_->effective_glow_intensity() : 0.0f);

             {
                 ImVec2           cursor_p = ImGui::GetCursorScreenPos();
                 ImVec2           pill_min(cursor_p.x - fps_pad_h,
                                 cursor_p.y - (pill_h - text_h) * 0.5f - fps_pad_v);
                 ImVec2           pill_max(cursor_p.x + fps_slot_w + fps_pad_h,
                                 cursor_p.y + text_h + (pill_h - text_h) * 0.5f + fps_pad_v);
                 const ui::Color& fps_fill   = perf.fps_fill;
                 const ui::Color& fps_border = perf.fps_border;
                 const ui::Color& fps_text   = perf.fps_text;

                 dl->AddRectFilled(pill_min,
                                   pill_max,
                                   IM_COL32(static_cast<uint8_t>(fps_fill.r * 255),
                                            static_cast<uint8_t>(fps_fill.g * 255),
                                            static_cast<uint8_t>(fps_fill.b * 255),
                                            255),
                                   pill_radius);
                 dl->AddRect(pill_min,
                             pill_max,
                             IM_COL32(static_cast<uint8_t>(fps_border.r * 255),
                                      static_cast<uint8_t>(fps_border.g * 255),
                                      static_cast<uint8_t>(fps_border.b * 255),
                                      235),
                             pill_radius,
                             0,
                             1.0f);
                 ImGui::PushStyleColor(ImGuiCol_Text,
                                       ImVec4(fps_text.r, fps_text.g, fps_text.b, 1.0f));
                 ImGui::SetCursorScreenPos(
                     ImVec2(cursor_p.x + (fps_slot_w - fps_text_w) * 0.5f, cursor_p.y));
                 ImGui::TextUnformatted(fps_buf.c_str());
                 if (ImGui::IsItemHovered())
                     ui::widgets::tooltip(fps_live
                                              ? "Active rendering frame rate"
                                              : "Idle: Spectra renders on demand to save CPU/GPU");
                 ImGui::PopStyleColor();
             }

             ImGui::PopFont();
         }});
}

std::vector<ImGuiIntegration::MenuItem> ImGuiIntegration::splitter_menu_items(
    SplitPane::PaneId splitter)
{
    std::vector<MenuItem> items;
    SplitPane*            root = dock_system_ ? dock_system_->split_view().root() : nullptr;
    SplitPane*            node = root ? root->find_by_id(splitter) : nullptr;
    if (!node || node->is_leaf())
        return items;
    using dock_arrange::SplitterAction;
    auto add = [&](SplitterAction action)
    {
        MenuItem item(dock_arrange::splitter_action_label(*node, action));
        if (dock_arrange::splitter_action_available(*node, action))
            item.callback = [this, splitter, action, label = item.label]()
            {
                auto run = [this, splitter, action]()
                {
                    SplitPane* r = dock_system_ ? dock_system_->split_view().root() : nullptr;
                    if (SplitPane* n = r ? r->find_by_id(splitter) : nullptr)
                        dock_arrange::apply_splitter_action(*dock_system_, *n, action);
                };
                if (dock_step_)
                    dock_step_(label, run);   // one undo step
                else
                    run();
            };
        items.push_back(std::move(item));
    };
    add(SplitterAction::Equalize);
    if (command_registry_ && command_registry_->find("view.equalize_splits")
        && dock_system_->split_view().pane_count() > 2)
        items.emplace_back("Equal Sizes for All Panes",
                           [this]() { command_registry_->execute("view.equalize_splits"); });
    add(SplitterAction::Swap);
    items.emplace_back("", nullptr);
    add(SplitterAction::CloseFirst);
    add(SplitterAction::CloseSecond);
    return items;
}

void ImGuiIntegration::draw_splitter_menu()
{
    const auto& colors = theme_colors();
    const float ui_s   = ui::overlay_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_2 * ui_s, ui::tokens::SPACE_2 * ui_s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, ui::tokens::RADIUS_LG * ui_s);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ui::tokens::SPACE_2 * ui_s, ui::tokens::SPACE_1 * ui_s));
    ImGui::PushStyleColor(
        ImGuiCol_PopupBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Border,
        ImVec4(colors.border_subtle.r, colors.border_subtle.g, colors.border_subtle.b, 0.4f));
    if (ImGui::BeginPopup("##splitter_ctx"))
    {
        const auto items = splitter_menu_items(splitter_menu_pane_);
        if (items.empty() || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();   // the split went away
        else
            draw_menu_rows(items, 0);
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
}

void ImGuiIntegration::draw_split_view_splitters()
{
    if (!dock_system_)
        return;

    auto*  draw_list = ui::canvas_overlay_draw_list();
    auto&  theme     = theme_colors();
    ImVec2 mouse     = ImGui::GetMousePos();

    // ── Non-split drag-to-split overlay ──────────────────────────────────
    // When NOT split and a tab is being dock-dragged, show edge zone
    // highlights to suggest splitting (like VSCode).
    if (!dock_system_->is_split() && dock_system_->is_dragging())
    {
        auto target = dock_system_->current_drop_target();
        // Only show edge zones (Left/Right/Top/Bottom), not Center
        if (target.zone != DropZone::None && target.zone != DropZone::Center)
        {
            Rect  hr               = target.highlight_rect;
            ImU32 highlight_color  = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                             static_cast<int>(theme.accent.g * 255),
                                             static_cast<int>(theme.accent.b * 255),
                                             40);
            ImU32 highlight_border = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                              static_cast<int>(theme.accent.g * 255),
                                              static_cast<int>(theme.accent.b * 255),
                                              160);

            draw_list->AddRectFilled(ImVec2(hr.x, hr.y),
                                     ImVec2(hr.x + hr.w, hr.y + hr.h),
                                     highlight_color,
                                     4.0f);
            draw_list->AddRect(ImVec2(hr.x, hr.y),
                               ImVec2(hr.x + hr.w, hr.y + hr.h),
                               highlight_border,
                               4.0f,
                               0,
                               2.0f);

            // Draw a label indicating the split direction
            const char* label = nullptr;
            switch (target.zone)
            {
                case DropZone::Left:
                    label = "Split Left";
                    break;
                case DropZone::Right:
                    label = "Split Right";
                    break;
                case DropZone::Top:
                    label = "Split Up";
                    break;
                case DropZone::Bottom:
                    label = "Split Down";
                    break;
                default:
                    break;
            }
            if (label)
            {
                ImVec2 lsz = ImGui::CalcTextSize(label);
                float  lx  = hr.x + (hr.w - lsz.x) * 0.5f;
                float  ly  = hr.y + (hr.h - lsz.y) * 0.5f;
                draw_list->AddText(ImVec2(lx, ly),
                                   IM_COL32(static_cast<int>(theme.accent.r * 255),
                                            static_cast<int>(theme.accent.g * 255),
                                            static_cast<int>(theme.accent.b * 255),
                                            200),
                                   label);
            }
        }
        return;   // No splitters to draw in non-split mode
    }

    if (!dock_system_->is_split())
        return;

    // Handle pane activation on mouse click in canvas area
    // (skip if mouse is over a pane tab header — that's handled by draw_pane_tab_headers)
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().WantCaptureMouse
        && !pane_tab_hovered_)
    {
        dock_system_->activate_pane_at(mouse.x, mouse.y);
    }

    // Handle splitter interaction
    // (not through a dialog or menu above it; a running drag goes on below)
    SplitPane* hovered_splitter =
        ui::canvas_has_pointer() ? dock_system_->split_view().splitter_at_point(mouse.x, mouse.y)
                                 : nullptr;
    if (hovered_splitter)
    {
        auto dir = hovered_splitter->split_direction();
        ImGui::SetMouseCursor(dir == SplitDirection::Horizontal ? ImGuiMouseCursor_ResizeEW
                                                                : ImGuiMouseCursor_ResizeNS);

        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            // Double-click: both sides get half.
            dock_system_->end_splitter_drag();
            if (SplitPane* sp = dock_system_->split_view().splitter_at_point(mouse.x, mouse.y))
            {
                sp->set_split_ratio(0.5f);
                dock_system_->update_layout(dock_system_->split_view().canvas_bounds());
                dock_system_->notify_layout_changed();
            }
        }
        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            dock_system_->begin_splitter_drag(mouse.x, mouse.y);
        }
        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)
                 && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        {
            // Right-click: Equal Sizes, Swap, Close Left / Right Pane (S2-21).
            splitter_menu_pane_ = hovered_splitter->id();
            ImGui::OpenPopup("##splitter_ctx");
        }
    }

    if (dock_system_->is_dragging_splitter())
    {
        auto* sp = dock_system_->split_view().dragging_splitter();
        if (sp)
        {
            float pos = (sp->split_direction() == SplitDirection::Horizontal) ? mouse.x : mouse.y;
            dock_system_->update_splitter_drag(pos);
            ImGui::SetMouseCursor(sp->split_direction() == SplitDirection::Horizontal
                                      ? ImGuiMouseCursor_ResizeEW
                                      : ImGuiMouseCursor_ResizeNS);
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            dock_system_->end_splitter_drag();
        }
    }

    // Draw splitter handles for all internal nodes
    auto pane_infos = dock_system_->get_pane_infos();

    // Walk the split tree to find internal nodes and draw their splitters
    std::function<void(SplitPane*)> draw_splitters = [&](SplitPane* node)
    {
        if (!node || node->is_leaf())
            return;

        Rect sr          = node->splitter_rect();
        bool is_dragging = dock_system_->is_dragging_splitter()
                           && dock_system_->split_view().dragging_splitter() == node;
        bool is_hovered = (hovered_splitter == node);

        // Splitter background
        ImU32 splitter_color = 0;
        if (is_dragging)
        {
            splitter_color = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                      static_cast<int>(theme.accent.g * 255),
                                      static_cast<int>(theme.accent.b * 255),
                                      200);
        }
        else if (is_hovered)
        {
            splitter_color = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                      static_cast<int>(theme.accent.g * 255),
                                      static_cast<int>(theme.accent.b * 255),
                                      130);
        }
        else
        {
            splitter_color = IM_COL32(static_cast<int>(theme.border_default.r * 255),
                                      static_cast<int>(theme.border_default.g * 255),
                                      static_cast<int>(theme.border_default.b * 255),
                                      120);
        }

        draw_list->AddRectFilled(ImVec2(sr.x, sr.y),
                                 ImVec2(sr.x + sr.w, sr.y + sr.h),
                                 splitter_color);

        // Draw a subtle grip indicator in the center of the splitter
        float cx         = sr.x + sr.w * 0.5f;
        float cy         = sr.y + sr.h * 0.5f;
        ImU32 grip_color = IM_COL32(static_cast<int>(theme.text_tertiary.r * 255),
                                    static_cast<int>(theme.text_tertiary.g * 255),
                                    static_cast<int>(theme.text_tertiary.b * 255),
                                    150);

        if (node->split_direction() == SplitDirection::Horizontal)
        {
            // Vertical splitter — draw horizontal grip dots
            for (int i = -2; i <= 2; ++i)
            {
                draw_list->AddCircleFilled(ImVec2(cx, cy + i * 6.0f), 1.5f, grip_color);
            }
        }
        else
        {
            // Horizontal splitter — draw vertical grip dots
            for (int i = -2; i <= 2; ++i)
            {
                draw_list->AddCircleFilled(ImVec2(cx + i * 6.0f, cy), 1.5f, grip_color);
            }
        }

        // Recurse into children
        draw_splitters(node->first());
        draw_splitters(node->second());
    };

    draw_splitters(dock_system_->split_view().root());
    draw_splitter_menu();

    // Draw active pane border highlight
    for (const auto& info : pane_infos)
    {
        if (info.is_active && pane_infos.size() > 1)
        {
            ImU32 border_color = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                          static_cast<int>(theme.accent.g * 255),
                                          static_cast<int>(theme.accent.b * 255),
                                          180);
            draw_list->AddRect(ImVec2(info.bounds.x, info.bounds.y),
                               ImVec2(info.bounds.x + info.bounds.w, info.bounds.y + info.bounds.h),
                               border_color,
                               0.0f,
                               0,
                               2.0f);
        }
    }

    // Draw drop zone highlight during drag-to-dock
    if (dock_system_->is_dragging())
    {
        auto target = dock_system_->current_drop_target();
        if (target.zone != DropZone::None)
        {
            Rect  hr               = target.highlight_rect;
            ImU32 highlight_color  = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                             static_cast<int>(theme.accent.g * 255),
                                             static_cast<int>(theme.accent.b * 255),
                                             60);
            ImU32 highlight_border = IM_COL32(static_cast<int>(theme.accent.r * 255),
                                              static_cast<int>(theme.accent.g * 255),
                                              static_cast<int>(theme.accent.b * 255),
                                              180);

            draw_list->AddRectFilled(ImVec2(hr.x, hr.y),
                                     ImVec2(hr.x + hr.w, hr.y + hr.h),
                                     highlight_color);
            draw_list->AddRect(ImVec2(hr.x, hr.y),
                               ImVec2(hr.x + hr.w, hr.y + hr.h),
                               highlight_border,
                               0.0f,
                               0,
                               2.0f);
        }
    }
}

// ───────────────────────────────────────────────────────────────────────────
// Topics drag-drop target on the canvas.
//
// While the user drags a "SPECTRA_TOPIC" payload from the Topics panel, an
// invisible drop overlay covers the canvas region.  The axes under the mouse
// is hit-tested via input_handler_; on drop, the panel's submit_subscribe()
// fires the subscribe IPC with the resolved axes index.
// ───────────────────────────────────────────────────────────────────────────
void ImGuiIntegration::draw_topic_drop_target(Figure& figure)
{
    if (!topics_panel_ || !topics_panel_->has_subscribe_callback()
        || topics_panel_->target_figure_id() == 0)
        return;

    draw_canvas_drop_overlay(
        figure,
        ui::topics::TOPIC_DRAG_TYPE,
        "##topic_drop_overlay",
        [this, &figure](const ImGuiPayload* p, const CanvasSpot& spot)
        {
            if (p->DataSize != sizeof(ui::topics::TopicDragPayload))
                return;
            const auto*    dp = static_cast<const ui::topics::TopicDragPayload*>(p->Data);
            std::string    name(dp->name);
            const uint32_t axes_idx = (spot.figure == &figure && spot.axes_index >= 0)
                                          ? static_cast<uint32_t>(spot.axes_index)
                                          : 0u;
            topics_panel_->submit_subscribe(name, topics_panel_->target_figure_id(), axes_idx);
            SPECTRA_LOG_INFO("topics",
                             "Drop subscribe topic=" + name + " axes=" + std::to_string(axes_idx));
        });
}

// What a field of a log does on a plot of fields over each other, null on others.
static const char* z_hint(const ImGuiIntegration::CanvasSpot& spot)
{
    if (!spot.axes || !ui::logs::LogBrowserPanel::lacks_z(*spot.axes))
        return nullptr;
    return dynamic_cast<const Axes3D*>(spot.axes) ? "Drop: z of its curves"
                                                  : "Drop: z, shown in 3D";
}

// Log-field drop target: a field dragged from the Log Browser onto a 2D axes
// is plotted there; dropped elsewhere on the canvas it goes to the first axes.
void ImGuiIntegration::draw_log_field_drop_target(Figure& figure)
{
    if (!log_browser_panel_ || !log_browser_panel_->has_axes_provider())
        return;

    draw_canvas_drop_overlay(
        figure,
        ui::logs::LOG_FIELD_DRAG_TYPE,
        "##log_field_drop_overlay",
        [this](const ImGuiPayload* p, const CanvasSpot& spot)
        {
            if (p->DataSize != sizeof(ui::logs::LogFieldDragPayload))
                return;
            const auto& dp = *static_cast<const ui::logs::LogFieldDragPayload*>(p->Data);
            // On a 3D plot it is a coordinate of its curves.
            if (dynamic_cast<Axes3D*>(spot.axes) && ui::logs::LogBrowserPanel::takes_z(*spot.axes))
                log_browser_panel_->plot_z(dp.file_id, dp.field_index, *spot.axes);
            else
                log_browser_panel_->plot_payload(dp, drop_axes(spot));
            // The panel that says why may be closed.
            if (toasts_ && log_browser_panel_->status_is_error())
                toasts_->warning("The field was not plotted", log_browser_panel_->status());
        },
        z_hint);
}

namespace
{
// The fields of a DATA_FIELD_DRAG_TYPE payload; empty when it is none.
ui::data_sidebar::DataSidebarModel::Fields dropped_fields(const ImGuiPayload& p)
{
    ui::data_sidebar::DataSidebarModel::Fields fields;
    constexpr size_t                           one = sizeof(ui::data_sidebar::DataFieldDragPayload);
    const auto                                 n   = static_cast<size_t>(p.DataSize);
    if (n % one != 0)
        return fields;
    const auto* first = static_cast<const ui::data_sidebar::DataFieldDragPayload*>(p.Data);
    fields.assign(first, first + n / one);
    return fields;
}

std::optional<ui::data_sidebar::XyFields> dropped_xy(const ImGuiPayload& p)
{
    if (p.DataSize != sizeof(ui::data_sidebar::XyFields))
        return std::nullopt;
    ui::data_sidebar::XyFields xy;
    std::memcpy(&xy, p.Data, sizeof(xy));
    return xy;
}
}   // namespace

// Data sidebar drop target for several fields, and for one whose source has no
// drop target of its own (CSV columns): plotted into the hovered 2D axes, else
// the first axes, of the figure under the mouse (any pane, not only the active
// one).  With Shift held each gets a new subplot in that figure.  Two fields
// dragged with the right button are plotted there one over the other.
void ImGuiIntegration::draw_data_field_drop_target(Figure& figure)
{
    if (!data_sidebar_)
        return;

    const auto target_at = [this, &figure](const CanvasSpot& spot)
    {
        ui::data_sidebar::PlotTarget target = data_sidebar_->model().current_target();
        target.solid                        = dynamic_cast<Axes3D*>(spot.axes);
        Axes* ax                            = drop_axes(spot);
        // A figure of another pane without a 2D plot gets one, as the
        // active figure does from current_target().
        if (!ax && spot.figure != &figure
            && !(target.solid && ui::logs::LogBrowserPanel::takes_z(*target.solid)))
            ax = &first_plot_or_new(undo_manager_, *spot.figure);
        if (ax)
        {
            target.axes       = ax;
            target.axes_index = 0;
            for (size_t i = 0; i < spot.figure->axes().size(); ++i)
                if (spot.figure->axes()[i].get() == ax)
                    target.axes_index = static_cast<uint32_t>(i);
            if (spot.figure_id != INVALID_FIGURE_ID)
                target.figure_id = spot.figure_id;
        }
        return target;
    };
    draw_canvas_drop_overlay(
        figure,
        ui::data_sidebar::DATA_FIELD_DRAG_TYPE,
        "##data_field_drop_overlay",
        [this, &target_at](const ImGuiPayload* p, const CanvasSpot& spot)
        {
            const auto fields = dropped_fields(*p);
            if (fields.empty())
                return;
            auto&      model  = data_sidebar_->model();
            const auto target = target_at(spot);
            if (ImGui::GetIO().KeyShift && model.can_plot_in_new_subplot(fields))
                model.plot_fields_apart(fields, target);
            else
                model.plot_fields(fields, target);
        },
        [this](const CanvasSpot& spot) -> const char*
        {
            const auto  fields = dropped_fields(*ImGui::GetDragDropPayload());
            const auto* from   = fields.size() == 1
                                     ? data_sidebar_->model().provider(fields[0].provider_index)
                                     : nullptr;
            return from && !ImGui::GetIO().KeyShift
                           && from->can_plot_xy(fields[0].source_key,
                                                fields[0].field_key,
                                                fields[0].field_key)
                       ? z_hint(spot)
                       : nullptr;
        });
    draw_canvas_drop_overlay(figure,
                             ui::data_sidebar::XY_FIELDS_DRAG_TYPE,
                             "##xy_fields_drop_overlay",
                             [this, &target_at](const ImGuiPayload* p, const CanvasSpot& spot)
                             {
                                 if (const auto xy = dropped_xy(*p))
                                     data_sidebar_->model().plot_xy(*xy, target_at(spot));
                             });
}

void ImGuiIntegration::draw_series_drop_target()
{
    if (!layout_manager_)
        return;
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    if (!payload || !payload->IsDataType(series_ops::SERIES_DRAG_TYPE)
        || payload->DataSize != static_cast<int>(sizeof(series_ops::SeriesDragPayload)))
        return;
    const Rect bounds = layout_manager_->canvas_rect();
    if (bounds.w < 1.0f || bounds.h < 1.0f)
        return;
    const auto dragged = *static_cast<const series_ops::SeriesDragPayload*>(payload->Data);
    const series_ops::SeriesRef source{series_ops::find_axes(series_ops_host_, dragged.owner),
                                       dragged.series};

    // The plot under the pointer among the figures on screen (every pane).
    std::vector<FigureId> shown;
    if (dock_system_ && dock_system_->is_split())
    {
        for (const SplitPane* pane : dock_system_->split_view().all_panes())
            if (pane && pane->figure_index() != INVALID_FIGURE_ID)
                shown.push_back(pane->figure_index());
    }
    else if (series_ops_host_.figure_ids && series_ops_host_.figure)
    {
        for (FigureId id : series_ops_host_.figure_ids())
            if (series_ops_host_.figure(id) == current_figure_)
                shown.push_back(id);
    }
    const ImVec2        mouse = ImGui::GetIO().MousePos;
    series_ops::AxesRef target;
    for (const auto& cand : series_ops::transfer_targets(series_ops_host_, source))
    {
        if (std::find(shown.begin(), shown.end(), cand.ref.figure) == shown.end())
            continue;
        const Rect& vp = cand.ref.axes->viewport();
        if (mouse.x >= vp.x && mouse.x <= vp.x + vp.w && mouse.y >= vp.y && mouse.y <= vp.y + vp.h)
        {
            target = cand.ref;
            break;
        }
    }

    if (target.axes)
    {
        const Rect& vp     = target.axes->viewport();
        ImDrawList* dl     = ui::canvas_overlay_draw_list();
        const auto& th     = theme_colors();
        const ImU32 fill   = IM_COL32(static_cast<int>(th.accent.r * 255),
                                    static_cast<int>(th.accent.g * 255),
                                    static_cast<int>(th.accent.b * 255),
                                    40);
        const ImU32 border = IM_COL32(static_cast<int>(th.accent.r * 255),
                                      static_cast<int>(th.accent.g * 255),
                                      static_cast<int>(th.accent.b * 255),
                                      220);
        dl->AddRectFilled(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), fill, 4.0f);
        dl->AddRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), border, 4.0f, 0, 2.0f);
    }

    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
        | ImGuiWindowFlags_NoBackground;
    if (ImGui::Begin("##series_drop_overlay", nullptr, flags))
    {
        ImGui::InvisibleButton("##drop_btn", ImVec2(bounds.w, bounds.h));
        if (ImGui::BeginDragDropTarget())
        {
            if (ImGui::AcceptDragDropPayload(series_ops::SERIES_DRAG_TYPE) && target.axes)
            {
                const bool   copy = ImGui::GetIO().KeyCtrl;
                const size_t n    = series_ops::transfer_series(series_ops_host_,
                                                                {source},
                                                             target,
                                                             copy,
                                                             copy ? "Copy series" : "Move series");
                ui::log_ui_action("legend", copy ? "drag_copy" : "drag_move", n ? "ok" : "none");
            }
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void ImGuiIntegration::draw_plugin_drop_targets(Figure& figure)
{
    if (canvas_drop_targets_.empty())
        return;
    // A copy: a drop may add or remove targets.
    const auto targets = canvas_drop_targets_;
    for (const CanvasDropTarget& t : targets)
    {
        draw_canvas_drop_overlay(
            figure,
            t.type.c_str(),
            t.window_id.c_str(),
            [&t](const ImGuiPayload* p, const CanvasSpot& spot)
            {
                if (t.fn)
                    t.fn(p->Data, static_cast<size_t>(p->DataSize), drop_axes(spot));
            });
    }
}

ImGuiIntegration::CanvasSpot ImGuiIntegration::canvas_spot_at(Figure& active,
                                                              float   x,
                                                              float   y) const
{
    CanvasSpot spot;
    spot.figure = &active;
    if (dock_system_ && dock_system_->is_split() && series_ops_host_.figure)
    {
        const SplitPane* pane = dock_system_->split_view().pane_at_point(x, y);
        if (pane && pane->figure_index() != INVALID_FIGURE_ID)
        {
            if (Figure* fig = series_ops_host_.figure(pane->figure_index()))
            {
                spot.figure    = fig;
                spot.figure_id = pane->figure_index();
            }
        }
    }
    auto inside = [x, y](const AxesBase& ax)
    {
        const Rect& vp = ax.viewport();
        return x >= vp.x && x <= vp.x + vp.w && y >= vp.y && y <= vp.y + vp.h;
    };
    // 3D axes first, as InputHandler::hit_test_all_axes does.
    const auto& all = spot.figure->all_axes();
    for (size_t i = 0; i < all.size(); ++i)
    {
        if (all[i] && inside(*all[i]))
        {
            spot.axes       = all[i].get();
            spot.axes_index = static_cast<int>(i);
            return spot;
        }
    }
    const auto& axes_2d = spot.figure->axes();
    for (size_t i = 0; i < axes_2d.size(); ++i)
    {
        if (axes_2d[i] && inside(*axes_2d[i]))
        {
            spot.axes       = axes_2d[i].get();
            spot.axes_index = static_cast<int>(i);
            return spot;
        }
    }
    return spot;
}

Axes* ImGuiIntegration::drop_axes(const CanvasSpot& spot)
{
    if (auto* ax = dynamic_cast<Axes*>(spot.axes))
        return ax;
    return spot.figure ? first_plot(*spot.figure) : nullptr;
}

void ImGuiIntegration::draw_canvas_drop_overlay(
    Figure&                                                            figure,
    const char*                                                        payload_type,
    const char*                                                        window_id,
    const std::function<void(const ImGuiPayload*, const CanvasSpot&)>& on_drop,
    const std::function<const char*(const CanvasSpot&)>&               hint)
{
    if (!layout_manager_)
        return;

    // Only show the drop overlay while a matching payload is being dragged.
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    if (!payload || !payload->IsDataType(payload_type))
        return;

    Rect bounds = layout_manager_->canvas_rect();
    if (bounds.w < 1.0f || bounds.h < 1.0f)
        return;

    // Highlight the axes currently under the mouse, in whichever pane, so the
    // user sees which plot the drop will land on.
    const ImGuiIO&   io   = ImGui::GetIO();
    const CanvasSpot spot = canvas_spot_at(figure, io.MousePos.x, io.MousePos.y);

    if (spot.axes)
    {
        const auto& vp     = spot.axes->viewport();
        ImDrawList* dl     = ui::canvas_overlay_draw_list();
        const auto& th     = theme_colors();
        ImU32       fill   = IM_COL32(static_cast<int>(th.accent.r * 255),
                              static_cast<int>(th.accent.g * 255),
                              static_cast<int>(th.accent.b * 255),
                              40);
        ImU32       border = IM_COL32(static_cast<int>(th.accent.r * 255),
                                static_cast<int>(th.accent.g * 255),
                                static_cast<int>(th.accent.b * 255),
                                220);
        dl->AddRectFilled(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), fill, 4.0f);
        dl->AddRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), border, 4.0f, 0, 2.0f);
        if (const char* text = hint ? hint(spot) : nullptr)
        {
            const ImVec2 size = ImGui::CalcTextSize(text);
            const ImVec2 pad  = ImGui::GetStyle().FramePadding;
            const ImVec2 at(vp.x + 0.5f * (vp.w - size.x), vp.y + 2.0f * pad.y + size.y);
            dl->AddRectFilled(ImVec2(at.x - 2.0f * pad.x, at.y - pad.y),
                              ImVec2(at.x + size.x + 2.0f * pad.x, at.y + size.y + pad.y),
                              ImGui::GetColorU32(ImGuiCol_PopupBg),
                              4.0f);
            dl->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), text);
        }
    }

    // Invisible drop-target window covering the canvas.  Inputs are enabled
    // only while a drag is in progress, so normal canvas mouse handling is
    // unaffected outside of drag-and-drop.
    ImGui::SetNextWindowPos(ImVec2(bounds.x, bounds.y));
    ImGui::SetNextWindowSize(ImVec2(bounds.w, bounds.h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                             | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoBringToFrontOnFocus
                             | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar
                             | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground;

    if (ImGui::Begin(window_id, nullptr, flags))
    {
        ImGui::InvisibleButton("##drop_btn", ImVec2(bounds.w, bounds.h));
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(payload_type))
                on_drop(p, spot);
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

// Welcome-state topic drop target.
//
// Shown when there are no figures yet (build_empty_ui).  The drop zone covers
// the viewport background.  We use BeginDragDropTargetViewport() which is
// independent of ImGui window Z-order: it activates whenever the mouse is
// over the main viewport and NOT hovering any floating window (Topics Panel,
// etc.).  On drop, submit_subscribe() fires with figure_id=0 so the daemon
// auto-creates a new figure for the window.
// ───────────────────────────────────────────────────────────────────────────
void ImGuiIntegration::draw_topic_drop_target_welcome()
{
    if (!topics_panel_ || !topics_panel_->has_subscribe_callback())
        return;

    draw_welcome_drop_overlay(
        ui::topics::TOPIC_DRAG_TYPE,
        [this](const ImGuiPayload* p)
        {
            if (p->DataSize != sizeof(ui::topics::TopicDragPayload))
                return;
            const auto* dp = static_cast<const ui::topics::TopicDragPayload*>(p->Data);
            std::string name(dp->name);
            // figure_id=0: the daemon creates a new figure for this window
            topics_panel_->submit_subscribe(name, 0, 0);
            SPECTRA_LOG_INFO("topics", "Welcome drop: subscribe topic=" + name + " (new figure)");
        });
}

// Welcome-state log-field drop target: the panel's axes provider creates a
// figure for the field.
void ImGuiIntegration::draw_log_field_drop_target_welcome()
{
    if (!log_browser_panel_ || !log_browser_panel_->has_axes_provider())
        return;

    draw_welcome_drop_overlay(ui::logs::LOG_FIELD_DRAG_TYPE,
                              [this](const ImGuiPayload* p)
                              {
                                  if (p->DataSize != sizeof(ui::logs::LogFieldDragPayload))
                                      return;
                                  log_browser_panel_->plot_payload(
                                      *static_cast<const ui::logs::LogFieldDragPayload*>(p->Data));
                              });
}

// Welcome-state drop target of the Data sidebar's fields: its target provider
// creates a figure for them.
void ImGuiIntegration::draw_data_field_drop_target_welcome()
{
    if (!data_sidebar_)
        return;

    draw_welcome_drop_overlay(
        ui::data_sidebar::DATA_FIELD_DRAG_TYPE,
        [this](const ImGuiPayload* p)
        {
            const auto fields = dropped_fields(*p);
            if (fields.empty())
                return;
            auto& model = data_sidebar_->model();
            if (ImGui::GetIO().KeyShift && model.can_plot_in_new_subplot(fields))
                model.plot_fields_apart(fields, model.current_target());
            else
                model.plot_fields(fields, model.current_target());
        });
    draw_welcome_drop_overlay(ui::data_sidebar::XY_FIELDS_DRAG_TYPE,
                              [this](const ImGuiPayload* p)
                              {
                                  auto& model = data_sidebar_->model();
                                  if (const auto xy = dropped_xy(*p))
                                      model.plot_xy(*xy, model.current_target());
                              });
}

void ImGuiIntegration::draw_plugin_drop_targets_welcome()
{
    if (welcome_drop_targets_.empty())
        return;
    // A copy: a drop may add or remove targets.
    const auto targets = welcome_drop_targets_;
    for (const WelcomeDropTarget& t : targets)
    {
        draw_welcome_drop_overlay(t.type.c_str(),
                                  [&t](const ImGuiPayload* p)
                                  {
                                      if (t.fn)
                                          t.fn(p->Data, static_cast<size_t>(p->DataSize));
                                  });
    }
}

void ImGuiIntegration::draw_welcome_drop_overlay(
    const char*                                     payload_type,
    const std::function<void(const ImGuiPayload*)>& on_drop)
{
    // Only run while a matching payload is being dragged.
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    if (!payload || !payload->IsDataType(payload_type))
        return;

    ImGuiIO&    io = ImGui::GetIO();
    const float w  = io.DisplaySize.x;
    const float h  = io.DisplaySize.y;

    // True when the mouse is over the background (no floating window underneath).
    const bool over_bg = !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow
                                                 | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    // Draw a visual hint so the user can see the drop zone.
    ImDrawList* dl     = ui::canvas_overlay_draw_list();
    const auto& th     = theme_colors();
    const float margin = 20.0f;

    ImU32 fill   = IM_COL32(static_cast<int>(th.accent.r * 255),
                          static_cast<int>(th.accent.g * 255),
                          static_cast<int>(th.accent.b * 255),
                          over_bg ? 40 : 18);
    ImU32 border = IM_COL32(static_cast<int>(th.accent.r * 255),
                            static_cast<int>(th.accent.g * 255),
                            static_cast<int>(th.accent.b * 255),
                            over_bg ? 220 : 90);
    dl->AddRectFilled(ImVec2(margin, margin), ImVec2(w - margin, h - margin), fill, 8.0f);
    dl->AddRect(ImVec2(margin, margin), ImVec2(w - margin, h - margin), border, 8.0f, 0, 2.0f);

    const char* label    = "Drop to create new figure";
    ImVec2      text_sz  = ImGui::CalcTextSize(label);
    ImU32       text_col = IM_COL32(static_cast<int>(th.accent.r * 255),
                              static_cast<int>(th.accent.g * 255),
                              static_cast<int>(th.accent.b * 255),
                              over_bg ? 220 : 100);
    dl->AddText(ImVec2((w - text_sz.x) * 0.5f, h * 0.65f), text_col, label);

    // Viewport-level drop target — bypasses window Z-order requirements.
    // BeginDragDropTargetViewport only checks mouse position vs viewport rect;
    // it does not require the current ImGui window to be the hovered window.
    if (over_bg)
    {
        if (ImGui::BeginDragDropTargetViewport(ImGui::GetMainViewport(), nullptr))
        {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(payload_type))
                on_drop(p);
            ImGui::EndDragDropTarget();
        }
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
