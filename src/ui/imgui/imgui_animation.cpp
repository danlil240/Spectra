#ifdef SPECTRA_USE_IMGUI

    #include "imgui_integration_internal.hpp"

    #include <array>
    #include <format>
    #include <spectra/axes.hpp>

    #include "core/legend_layout.hpp"
    #include "ui/overlay/overlay_scale.hpp"

    #ifndef M_PI
        #define M_PI 3.14159265358979323846
    #endif

namespace spectra
{

// ─── Timeline Panel ──────────────────────────────────────────────────────────

// Helper: transport icon button with modern styling
static bool transport_button(const char*            icon_label,
                             bool                   active,
                             bool                   accent,
                             ImFont*                font,
                             float                  size,
                             const ui::ThemeColors& colors)
{
    ImGui::PushFont(font);

    ImVec4 bg;
    ImVec4 bg_hover;
    ImVec4 bg_active;
    ImVec4 text_col;
    if (accent)
    {
        bg       = ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.9f);
        bg_hover = ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f);
        bg_active =
            ImVec4(colors.accent.r * 0.8f, colors.accent.g * 0.8f, colors.accent.b * 0.8f, 1.0f);
        text_col =
            ImVec4(colors.text_inverse.r, colors.text_inverse.g, colors.text_inverse.b, 1.0f);
    }
    else if (active)
    {
        bg = ImVec4(colors.accent_muted.r, colors.accent_muted.g, colors.accent_muted.b, 0.35f);
        bg_hover =
            ImVec4(colors.accent_subtle.r, colors.accent_subtle.g, colors.accent_subtle.b, 0.5f);
        bg_active =
            ImVec4(colors.accent_muted.r, colors.accent_muted.g, colors.accent_muted.b, 0.6f);
        text_col = ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f);
    }
    else
    {
        bg = ImVec4(0, 0, 0, 0);
        bg_hover =
            ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 0.1f);
        bg_active =
            ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 0.2f);
        text_col = ImVec4(colors.text_secondary.r,
                          colors.text_secondary.g,
                          colors.text_secondary.b,
                          0.85f);
    }

    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bg_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, bg_active);
    ImGui::PushStyleColor(ImGuiCol_Text, text_col);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_MD * ui::overlay_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    bool clicked = ImGui::Button(icon_label, ImVec2(size, size));

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(4);
    ImGui::PopFont();
    return clicked;
}

float ImGuiIntegration::timeline_panel_height(float unscaled) const
{
    const float s = ui::overlay_scale();
    // At least the controls and the ruler below them.
    const float min_h = 150.0f * s + timeline_rows_h_;
    const float max_h = std::max(min_h + 30.0f * s, ImGui::GetIO().DisplaySize.y * 0.55f);
    return std::clamp(unscaled * s + timeline_rows_h_, min_h, max_h);
}

void ImGuiIntegration::draw_timeline_panel()
{
    if (!timeline_editor_)
        return;

    const auto& colors = ui::theme();
    ImGuiIO&    io     = ImGui::GetIO();

    const float s      = ui::overlay_scale();
    float panel_height = layout_manager_ ? layout_manager_->bottom_panel_height() : 200.0f * s;
    if (panel_height < 1.0f)
        return;   // Animating closed

    float status_bar_h =
        layout_manager_ ? layout_manager_->status_bar_height() : LayoutManager::STATUS_BAR_HEIGHT;
    float panel_y     = io.DisplaySize.y - status_bar_h - panel_height;
    float nav_w       = layout_manager_ ? layout_manager_->nav_rail_animated_width() : 48.0f;
    float inspector_w = layout_manager_ ? layout_manager_->inspector_animated_width() : 0.0f;
    float left_w      = layout_manager_ ? layout_manager_->left_panel_rect().w : 0.0f;
    float panel_x     = nav_w + left_w;
    float panel_w     = io.DisplaySize.x - panel_x - inspector_w;

    // Top-edge resize splitter (6 px grab zone) so users can resize the timeline panel
    {
        const ImVec2 mouse     = io.MousePos;
        const bool   on_handle = mouse.x >= panel_x && mouse.x <= panel_x + panel_w
                               && mouse.y >= panel_y - 4.0f && mouse.y <= panel_y + 4.0f;
        if (on_handle || timeline_resizing_)
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (on_handle && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            timeline_resizing_ = true;
        if (timeline_resizing_)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                const float new_h = timeline_panel_height(
                    (io.DisplaySize.y - status_bar_h - mouse.y - timeline_rows_h_) / s);
                timeline_height_ = (new_h - timeline_rows_h_) / s;
                panel_height     = new_h;
                panel_y          = io.DisplaySize.y - status_bar_h - panel_height;
                if (layout_manager_)
                    layout_manager_->set_bottom_panel_height(new_h);
            }
            else
            {
                timeline_resizing_ = false;
            }
        }
    }

    // Draw top-border accent line via background draw list
    ImDrawList* bg_dl      = ImGui::GetBackgroundDrawList();
    ImU32       accent_col = IM_COL32(static_cast<int>(colors.accent.r * 255),
                                static_cast<int>(colors.accent.g * 255),
                                static_cast<int>(colors.accent.b * 255),
                                timeline_resizing_ ? 255 : 180);
    bg_dl->AddRectFilled(ImVec2(panel_x, panel_y - 1.0f),
                         ImVec2(panel_x + panel_w, panel_y + (timeline_resizing_ ? 2.0f : 1.0f)),
                         accent_col);

    ImGui::SetNextWindowPos(ImVec2(panel_x, panel_y));
    ImGui::SetNextWindowSize(ImVec2(panel_w, panel_height));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
                             | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar
                             | ImGuiWindowFlags_NoScrollbar
                             | ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Border,
        ImVec4(colors.border_default.r, colors.border_default.g, colors.border_default.b, 0.3f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_4 * s, ui::tokens::SPACE_2 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    if (ImGui::Begin("##timeline_panel", nullptr, flags))
    {
        const float btn_sz  = 32.0f * s;
        const float btn_gap = 6.0f * s;
        const float left    = ImGui::GetCursorPosX();
        const float right   = left + ImGui::GetContentRegionAvail().x;
        const float title_y = ImGui::GetCursorPosY();

        // ── Panel eyebrow ──
        ImGui::PushFont(font_heading_);
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(colors.text_tertiary.r, colors.text_tertiary.g, colors.text_tertiary.b, 1.0f));
        ImGui::TextUnformatted("TIMELINE");
        const float title_w = ImGui::GetItemRectSize().x;
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 4.0f * s));

        // ── Header row: transport controls (left) + time display (right) ──
        auto pb_state   = timeline_editor_->playback_state();
        bool is_playing = (pb_state == PlaybackState::Playing);
        bool is_paused  = (pb_state == PlaybackState::Paused);

        // Recessed container pill behind the transport cluster (4 buttons).
        {
            constexpr int cluster_btns = 4;
            const float   pad          = 5.0f * s;
            float         cluster_w =
                static_cast<float>(cluster_btns) * btn_sz + (cluster_btns - 1) * btn_gap;
            ImVec2      cp  = ImGui::GetCursorScreenPos();
            ImDrawList* tdl = ImGui::GetWindowDrawList();
            tdl->AddRectFilled(ImVec2(cp.x - pad, cp.y - pad),
                               ImVec2(cp.x + cluster_w + pad, cp.y + btn_sz + pad),
                               IM_COL32(static_cast<int>(colors.bg_primary.r * 255),
                                        static_cast<int>(colors.bg_primary.g * 255),
                                        static_cast<int>(colors.bg_primary.b * 255),
                                        140),
                               ui::tokens::RADIUS_LG * s);
            tdl->AddRect(ImVec2(cp.x - pad, cp.y - pad),
                         ImVec2(cp.x + cluster_w + pad, cp.y + btn_sz + pad),
                         IM_COL32(static_cast<int>(colors.border_subtle.r * 255),
                                  static_cast<int>(colors.border_subtle.g * 255),
                                  static_cast<int>(colors.border_subtle.b * 255),
                                  120),
                         ui::tokens::RADIUS_LG * s);
        }
        const float first_row_y = ImGui::GetCursorPosY();
        float       row_y       = first_row_y;
        float       row_x       = left + (font_icon_ ? 4.0f * btn_sz + 3.0f * btn_gap : 0.0f);

        // Step backward
        if (font_icon_)
        {
            if (transport_button(ui::icon_str(ui::Icon::StepBackward),
                                 false,
                                 false,
                                 font_icon_,
                                 btn_sz,
                                 colors))
            {
                timeline_editor_->step_backward();
            }
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip("Step Frame Back ([)");
            ImGui::SameLine(0, btn_gap);

            // Stop
            if (transport_button(ui::icon_str(ui::Icon::Stop),
                                 false,
                                 false,
                                 font_icon_,
                                 btn_sz,
                                 colors))
            {
                timeline_editor_->stop();
            }
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip("Stop & Reset to Start");
            ImGui::SameLine(0, btn_gap);

            // Play/Pause — accent filled when playing
            const char* play_icon =
                is_playing ? ui::icon_str(ui::Icon::Pause) : ui::icon_str(ui::Icon::Play);
            if (transport_button(play_icon, is_paused, is_playing, font_icon_, btn_sz, colors))
            {
                timeline_editor_->toggle_play();
            }
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip(is_playing ? "Pause (Space)" : "Play (Space)");
            ImGui::SameLine(0, btn_gap);

            // Step forward
            if (transport_button(ui::icon_str(ui::Icon::StepForward),
                                 false,
                                 false,
                                 font_icon_,
                                 btn_sz,
                                 colors))
            {
                timeline_editor_->step_forward();
            }
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip("Step Frame Forward (])");
        }

        // Loop / Snap / Speed / FPS / Duration controls, on the centre line of
        // the buttons.  What does not fit starts a new row.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::tokens::SPACE_2 * s, 4.0f * s));
        const float frame_h = ImGui::GetFrameHeight();
        const auto  place   = [&](float width, float gap)
        {
            if (row_x + gap + width > right && row_x > left)
            {
                row_x = left;
                row_y += (btn_sz + frame_h) * 0.5f + btn_gap;
            }
            else
            {
                row_x += gap;
            }
            ImGui::SetCursorPos(ImVec2(row_x, row_y + (btn_sz - frame_h) * 0.5f));
            row_x += width;
        };
        const auto chip = [&](const char* label, float gap)
        {
            place(ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f, gap);
            return ImGui::Button(label);
        };
        {
            const LoopMode lm = timeline_editor_->loop_mode();
            const char*    loop_lbl =
                (lm == LoopMode::Loop) ? "Loop" : (lm == LoopMode::PingPong ? "Ping-Pong" : "Once");
            if (chip(loop_lbl, 14.0f * s))
            {
                const LoopMode next =
                    (lm == LoopMode::None)
                        ? LoopMode::Loop
                        : (lm == LoopMode::Loop ? LoopMode::PingPong : LoopMode::None);
                timeline_editor_->set_loop_mode(next);
            }
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip("Loop mode (click to cycle Once / Loop / Ping-Pong)");

            // Recorded data has no frames, and its length is given.
            const bool     frames   = !timeline_editor_->recorded();
            const SnapMode sm       = timeline_editor_->snap_mode();
            const char*    snap_lbl = (sm == SnapMode::Frame)
                                          ? "Snap:Frame"
                                          : (sm == SnapMode::Beat ? "Snap:Beat" : "Snap:Off");
            if (frames && chip(snap_lbl, btn_gap))
            {
                const SnapMode next =
                    (sm == SnapMode::None)
                        ? SnapMode::Frame
                        : (sm == SnapMode::Frame ? SnapMode::Beat : SnapMode::None);
                timeline_editor_->set_snap_mode(next);
            }
            if (frames && ImGui::IsItemHovered())
                ui::widgets::tooltip("Scrub snap mode (hold Alt to temporarily bypass)");

            const float       cur_speed = timeline_editor_->playback_speed();
            const std::string speed_lbl = std::format("{:.2g}x", cur_speed);
            if (chip(speed_lbl.c_str(), btn_gap))
            {
                // A recording can last for hours.
                const std::array<float, 4> kSpeeds = frames ? std::array{0.25f, 0.5f, 1.0f, 2.0f}
                                                            : std::array{0.25f, 1.0f, 5.0f, 20.0f};
                float                      next_s  = 1.0f;
                for (size_t si = 0; si < 4; ++si)
                {
                    if (std::abs(cur_speed - kSpeeds[si]) < 0.05f)
                    {
                        next_s = kSpeeds[(si + 1) % 4];
                        break;
                    }
                }
                timeline_editor_->set_playback_speed(next_s);
            }
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip(frames
                                         ? "Playback speed (click to cycle 0.25x / 0.5x / 1x / 2x)"
                                         : "Playback speed (click to cycle 0.25x / 1x / 5x / 20x)");

            const float       cur_fps = timeline_editor_->fps();
            const std::string fps_lbl = std::format("{:.0f}fps", cur_fps);
            if (frames && chip(fps_lbl.c_str(), btn_gap))
            {
                const float next_fps =
                    (cur_fps < 27.0f) ? 30.0f : (cur_fps < 45.0f ? 60.0f : 24.0f);
                timeline_editor_->set_fps(next_fps);
            }
            if (frames && ImGui::IsItemHovered())
                ui::widgets::tooltip("Timeline frame rate (click to cycle 24 / 30 / 60 FPS)");

            if (frames)
            {
                place(62.0f * s, btn_gap);
                ImGui::SetNextItemWidth(62.0f * s);
            }
            float dur = timeline_editor_->duration();
            if (frames && ImGui::DragFloat("##tl_dur", &dur, 0.1f, 0.5f, 3600.0f, "%.1fs"))
                timeline_editor_->set_duration(std::max(0.5f, dur));
            if (frames && ImGui::IsItemHovered())
                ui::widgets::tooltip("Timeline duration (seconds)");
        }
        ImGui::PopStyleVar();
        if (const float rows_h = row_y - first_row_y; rows_h != timeline_rows_h_)
        {
            timeline_rows_h_ = rows_h;
            if (layout_manager_)
                layout_manager_->set_bottom_panel_target(timeline_target_height());
        }

        // Time + frame readout, right-aligned: at the end of the row, or next to
        // the title when the row is full.
        {
            std::string time_buf =
                std::format("{} / {}",
                            timeline_editor_->time_text(timeline_editor_->playhead()),
                            timeline_editor_->time_text(timeline_editor_->duration()));
            if (!timeline_editor_->recorded())
                time_buf += std::format("  (F {}/{})",
                                        timeline_editor_->current_frame(),
                                        timeline_editor_->frame_count());
            const float time_w = ImGui::CalcTextSize(time_buf.c_str()).x;
            const float time_x = right - time_w;
            if (time_x >= row_x + 12.0f * s)
                ImGui::SetCursorPos(
                    ImVec2(time_x, row_y + (btn_sz - ImGui::GetTextLineHeight()) * 0.5f));
            else
                ImGui::SetCursorPos(ImVec2(std::max(time_x, left + title_w + 12.0f * s), title_y));
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_secondary.r,
                                         colors.text_secondary.g,
                                         colors.text_secondary.b,
                                         0.85f));
            ImGui::TextUnformatted(time_buf.c_str());
            ImGui::PopStyleColor();
        }

        // Subtle separator
        ImGui::SetCursorPos(ImVec2(left, row_y + btn_sz + ImGui::GetStyle().ItemSpacing.y));
        ImGui::Spacing();
        // The room that is left goes to the ruler.
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, ui::tokens::SPACE_1 * s));
        {
            ImVec2 p  = ImGui::GetCursorScreenPos();
            float  py = std::floor(p.y);
            float  w  = ImGui::GetContentRegionAvail().x;
            ImGui::GetWindowDrawList()->AddLine(
                ImVec2(p.x, py),
                ImVec2(p.x + w, py),
                IM_COL32(static_cast<int>(colors.border_subtle.r * 255),
                         static_cast<int>(colors.border_subtle.g * 255),
                         static_cast<int>(colors.border_subtle.b * 255),
                         40));
            ImGui::Dummy(ImVec2(0, 1));
        }

        // Transport row ends with cursor on the right (time display SameLine).
        // Reset to the content left edge so the timeline fills the full panel width.
        // ImGui 1.92+ requires an item after SetCursorPos when extending boundaries.
        ImGui::SetCursorPosX(0.0f);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::PopStyleVar();

        float remaining_h = ImGui::GetContentRegionAvail().y;
        float content_w   = ImGui::GetContentRegionAvail().x;
        if (remaining_h >= 1.0f && content_w >= 1.0f)
            timeline_editor_->draw(content_w, remaining_h);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

// The corner of @p axes where a w x h panel hides the least data and not the legend.
static ImVec2 free_corner(const Axes& axes, const LegendConfig& legend, float w, float h)
{
    using namespace legend_layout;
    const Rect&    plot          = axes.viewport();
    LegendPosition legend_corner = LegendPosition::None;
    if (legend.visible && !legend_entries(axes).empty())
        legend_corner = legend.position == LegendPosition::Best
                            ? choose_best_corner(axes, plot, 160.0f, 40.0f, MARGIN)
                            : legend.position;
    LegendPosition best       = BEST_CANDIDATES[0];
    size_t         best_score = static_cast<size_t>(-1);
    for (LegendPosition pos : BEST_CANDIDATES)
    {
        size_t score = overlap_score(axes, plot, pos, w, h, MARGIN);
        if (pos == legend_corner)
            score += static_cast<size_t>(FILL_OVERLAP_WEIGHT);
        if (score < best_score)
        {
            best_score = score;
            best       = pos;
        }
    }
    const Rect r = legend_layout::detail::corner_rect(best, plot, w, h, MARGIN);
    return {r.x, r.y};
}

void ImGuiIntegration::draw_knobs_panel()
{
    if (!knob_manager_ || knob_manager_->empty())
        return;
    if (!knob_manager_->is_visible())
        return;

    auto& theme = ui::theme();
    auto& knobs = knob_manager_->knobs();

    // Initial position: top-right of canvas with padding (user can drag it anywhere),
    // with one plot the corner of it that hides the least.
    float canvas_x = layout_manager_ ? layout_manager_->canvas_rect().x : 0.0f;
    float canvas_y = layout_manager_ ? layout_manager_->canvas_rect().y : 0.0f;
    float canvas_w =
        layout_manager_ ? layout_manager_->canvas_rect().w : ImGui::GetIO().DisplaySize.x;

    const float s       = ui::overlay_scale();
    float       panel_w = 260.0f * s;
    float       pad     = 12.0f * s;
    float       pos_x   = canvas_x + canvas_w - panel_w - pad;
    float       pos_y   = canvas_y + pad;

    const Axes* only_plot = nullptr;
    if (current_figure_ && current_figure_->axes().size() == 1
        && current_figure_->all_axes().empty())
        only_plot = current_figure_->axes().front().get();
    if (!knobs_panel_placed_ && only_plot && only_plot->viewport().w > 0.0f)
    {
        // Title bar, and a caption with its control for each knob.
        const float row = 2.0f * ImGui::GetFrameHeightWithSpacing();
        const float h   = ImGui::GetFrameHeight() + row * static_cast<float>(knobs.size());
        ImGui::SetNextWindowPos(free_corner(*only_plot, current_figure_->legend(), panel_w, h));
        knobs_panel_placed_ = true;
    }
    else
        ImGui::SetNextWindowPos(ImVec2(pos_x, pos_y), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panel_w, 0.0f), ImGuiCond_FirstUseEver);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize
                             | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoFocusOnAppearing;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_LG * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_4 * s, ui::tokens::SPACE_3 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ui::tokens::SPACE_2 * s, ui::tokens::SPACE_2 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowTitleAlign, ImVec2(0.0f, 0.5f));
    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(theme.bg_elevated.r, theme.bg_elevated.g, theme.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Border,
        ImVec4(theme.border_subtle.r, theme.border_subtle.g, theme.border_subtle.b, 0.4f));
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(theme.text_primary.r,
                                 theme.text_primary.g,
                                 theme.text_primary.b,
                                 theme.text_primary.a));
    ImGui::PushStyleColor(
        ImGuiCol_TitleBg,
        ImVec4(theme.bg_tertiary.r, theme.bg_tertiary.g, theme.bg_tertiary.b, 0.95f));
    ImGui::PushStyleColor(
        ImGuiCol_TitleBgActive,
        ImVec4(theme.accent.r * 0.3f, theme.accent.g * 0.3f, theme.accent.b * 0.3f, 0.95f));
    ImGui::PushStyleColor(
        ImGuiCol_TitleBgCollapsed,
        ImVec4(theme.bg_tertiary.r, theme.bg_tertiary.g, theme.bg_tertiary.b, 0.7f));

    bool collapsed = knob_manager_->is_collapsed();
    ImGui::SetNextWindowCollapsed(collapsed, ImGuiCond_Once);

    bool panel_open = true;
    if (!ImGui::Begin(" Parameters", &panel_open, flags | ImGuiWindowFlags_NoScrollbar))
    {
        if (!panel_open)
            knob_manager_->set_visible(false);
        // Window is collapsed — record rect (title bar only) and sync state
        ImVec2 wpos        = ImGui::GetWindowPos();
        ImVec2 wsz         = ImGui::GetWindowSize();
        knobs_panel_rect_  = {wpos.x, wpos.y, wsz.x, wsz.y};
        bool now_collapsed = ImGui::IsWindowCollapsed();
        if (now_collapsed != collapsed)
            knob_manager_->set_collapsed(now_collapsed);
        ImGui::End();
        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(4);
        return;
    }
    if (!panel_open)
    {
        knob_manager_->set_visible(false);
        ImGui::End();
        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(4);
        return;
    }

    // Record full panel rect for tab-bar occlusion check
    {
        ImVec2 wpos       = ImGui::GetWindowPos();
        ImVec2 wsz        = ImGui::GetWindowSize();
        knobs_panel_rect_ = {wpos.x, wpos.y, wsz.x, wsz.y};
    }

    // Sync collapse state (user may have clicked the collapse arrow)
    {
        bool now_collapsed = ImGui::IsWindowCollapsed();
        if (now_collapsed != collapsed)
            knob_manager_->set_collapsed(now_collapsed);
        collapsed = now_collapsed;
    }

    if (!collapsed)
    {
        bool any_changed = false;

        // Accent color for sliders
        ImGui::PushStyleColor(ImGuiCol_SliderGrab,
                              ImVec4(theme.accent.r, theme.accent.g, theme.accent.b, 1.0f));
        ImGui::PushStyleColor(
            ImGuiCol_SliderGrabActive,
            ImVec4(theme.accent.r * 0.85f, theme.accent.g * 0.85f, theme.accent.b * 0.85f, 1.0f));
        ImGui::PushStyleColor(
            ImGuiCol_FrameBg,
            ImVec4(theme.bg_tertiary.r, theme.bg_tertiary.g, theme.bg_tertiary.b, 0.6f));
        ImGui::PushStyleColor(
            ImGuiCol_FrameBgHovered,
            ImVec4(theme.bg_tertiary.r, theme.bg_tertiary.g, theme.bg_tertiary.b, 0.8f));
        ImGui::PushStyleColor(
            ImGuiCol_FrameBgActive,
            ImVec4(theme.bg_tertiary.r, theme.bg_tertiary.g, theme.bg_tertiary.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_CheckMark,
                              ImVec4(theme.accent.r, theme.accent.g, theme.accent.b, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_SM);
        ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, ui::tokens::RADIUS_SM);

        float label_w = 0.0f;
        for (auto& k : knobs)
        {
            float tw = ImGui::CalcTextSize(k.name.c_str()).x;
            if (tw > label_w)
                label_w = tw;
        }
        label_w = std::min(label_w + 8.0f, panel_w * 0.4f);

        for (size_t i = 0; i < knobs.size(); ++i)
        {
            auto& k = knobs[i];
            ImGui::PushID(static_cast<int>(i));

            // Label
            ImGui::TextColored(
                ImVec4(theme.text_primary.r, theme.text_primary.g, theme.text_primary.b, 0.9f),
                "%s",
                k.name.c_str());

            // Control on same line or next line depending on type
            float avail = ImGui::GetContentRegionAvail().x;

            // The value of a slider stands at the end of the name's row, as the
            // handle would cover it on the track.
            const bool slider =
                k.type == KnobType::Int || (k.type == KnobType::Float && k.step <= 0.0f);
            const std::string value   = k.type == KnobType::Int ? std::to_string(k.int_value())
                                                                : std::format("{:.6g}", k.value);
            const float       value_x = avail - ImGui::CalcTextSize(value.c_str()).x;
            const bool        in_row =
                slider
                && ImGui::CalcTextSize(k.name.c_str()).x + ImGui::GetStyle().ItemSpacing.x
                       <= value_x;
            if (in_row)
            {
                ImGui::SameLine(ImGui::GetCursorPosX() + value_x);
                ImGui::TextUnformatted(value.c_str());
            }
            // Hidden on the track, not left out: typing (Ctrl+click) starts with it.
            ImVec4 track_text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            if (in_row && !ImGui::TempInputIsActive(ImGui::GetID("##v")))
                track_text.w = 0.0f;
            ImGui::PushStyleColor(ImGuiCol_Text, track_text);

            switch (k.type)
            {
                case KnobType::Float:
                {
                    ImGui::SetNextItemWidth(avail);
                    float old_val = k.value;
                    if (k.step > 0.0f)
                    {
                        // Discrete stepping — use drag float
                        ImGui::DragFloat("##v", &k.value, k.step, k.min_val, k.max_val, "%.6g");
                    }
                    else
                    {
                        ImGui::SliderFloat("##v", &k.value, k.min_val, k.max_val, "%.6g");
                    }
                    k.value = std::clamp(k.value, k.min_val, k.max_val);
                    if (k.value != old_val)
                    {
                        if (k.on_change)
                            k.on_change(k.value);
                        knob_manager_->mark_dirty(k.name, k.value);
                        any_changed = true;
                    }
                    break;
                }
                case KnobType::Int:
                {
                    ImGui::SetNextItemWidth(avail);
                    int iv     = k.int_value();
                    int old_iv = iv;
                    ImGui::SliderInt("##v",
                                     &iv,
                                     static_cast<int>(k.min_val),
                                     static_cast<int>(k.max_val));
                    k.value = static_cast<float>(iv);
                    if (iv != old_iv)
                    {
                        if (k.on_change)
                            k.on_change(k.value);
                        knob_manager_->mark_dirty(k.name, k.value);
                        any_changed = true;
                    }
                    break;
                }
                case KnobType::Bool:
                {
                    bool bv     = k.bool_value();
                    bool old_bv = bv;
                    ui::widgets::checkbox_field("##v", bv);
                    k.value = bv ? 1.0f : 0.0f;
                    if (bv != old_bv)
                    {
                        if (k.on_change)
                            k.on_change(k.value);
                        knob_manager_->mark_dirty(k.name, k.value);
                        any_changed = true;
                    }
                    break;
                }
                case KnobType::Choice:
                {
                    ImGui::SetNextItemWidth(avail);
                    int ci     = k.choice_index();
                    int old_ci = ci;
                    if (ImGui::BeginCombo("##v",
                                          (ci >= 0 && ci < static_cast<int>(k.choices.size()))
                                              ? k.choices[ci].c_str()
                                              : ""))
                    {
                        for (int j = 0; j < static_cast<int>(k.choices.size()); ++j)
                        {
                            bool selected = (j == ci);
                            if (ImGui::Selectable(k.choices[j].c_str(), selected))
                            {
                                ci      = j;
                                k.value = static_cast<float>(j);
                            }
                            if (selected)
                                ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    if (ci != old_ci)
                    {
                        if (k.on_change)
                            k.on_change(k.value);
                        knob_manager_->mark_dirty(k.name, k.value);
                        any_changed = true;
                    }
                    break;
                }
            }

            ImGui::PopStyleColor();

            // Small spacing between knobs
            if (i + 1 < knobs.size())
                ImGui::Spacing();

            ImGui::PopID();
        }

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(6);

        if (any_changed)
        {
            knob_manager_->notify_any_changed();
        }
    }

    ImGui::End();
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(4);
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
