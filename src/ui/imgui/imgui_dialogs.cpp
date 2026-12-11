#ifdef SPECTRA_USE_IMGUI

    #include <cstdio>
    #include <ranges>

    #include "imgui_integration_internal.hpp"
    #include "ui/theme/theme_imgui.hpp"

    #include "../../../third_party/tinyfiledialogs.h"
    #include "axes_context_menu_model.hpp"
    #include "ui/commands/axis_scale_actions.hpp"
    #include "ui/overlay/inspector_undo.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/docking/split_view.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/ui_interaction_log.hpp"

namespace spectra
{

void ImGuiIntegration::draw_csv_dialog()
{
    const auto& colors = ui::theme();

    ImGuiIO& io       = ImGui::GetIO();
    float    dialog_w = 480.0f;
    float    dialog_h = 520.0f;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(dialog_w, dialog_h), ImGuiCond_Appearing);

    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_TitleBg,
        ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_TitleBgActive,
        ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_4, ui::tokens::SPACE_3));

    bool open = csv_dialog_open_;
    if (ImGui::Begin("CSV Column Picker##csv_dialog", &open, ImGuiWindowFlags_NoCollapse))
    {
        // File info
        ImGui::TextColored(
            ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 1.0f),
            "File:");
        ImGui::SameLine();
        ImGui::TextWrapped("%s", csv_file_path_.c_str());

        if (!csv_error_.empty())
        {
            ImGui::TextColored(ui::to_imvec4(colors.error), "Error: %s", csv_error_.c_str());
        }

        if (csv_data_loaded_ && csv_data_.num_cols > 0)
        {
            ImGui::Separator();
            ImGui::Text("Columns: %zu  |  Rows: %zu", csv_data_.num_cols, csv_data_.num_rows);
            ImGui::Spacing();

            // X Column combo
            auto combo_item = [&](const char* label, int* current, bool allow_none = false)
            {
                ImGui::SetNextItemWidth(220.0f);
                if (ImGui::BeginCombo(
                        label,
                        (*current >= 0 && *current < static_cast<int>(csv_data_.headers.size()))
                            ? csv_data_.headers[*current].c_str()
                            : (allow_none ? "(none)" : "---")))
                {
                    if (allow_none)
                    {
                        if (ImGui::Selectable("(none)", *current == -1))
                            *current = -1;
                    }
                    for (int c = 0; c < static_cast<int>(csv_data_.headers.size()); ++c)
                    {
                        bool is_sel = (*current == c);
                        if (ImGui::Selectable(csv_data_.headers[c].c_str(), is_sel))
                            *current = c;
                        if (is_sel)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            };

            combo_item("X Column (shared)", &csv_col_x_);

            ImGui::Spacing();
            ImGui::TextColored(ImVec4(colors.text_secondary.r,
                                      colors.text_secondary.g,
                                      colors.text_secondary.b,
                                      1.0f),
                               "Y Columns (select multiple):");

            // Multi-select Y columns via checkboxes in a scrollable child
            auto is_selected = [&](int col) {
                return std::find(csv_selected_y_.begin(), csv_selected_y_.end(), col)
                       != csv_selected_y_.end();
            };
            auto toggle = [&](int col)
            {
                auto it = std::find(csv_selected_y_.begin(), csv_selected_y_.end(), col);
                if (it != csv_selected_y_.end())
                    csv_selected_y_.erase(it);
                else
                    csv_selected_y_.push_back(col);
            };

            if (ImGui::BeginChild("##csv_y_cols", ImVec2(0, 100), ImGuiChildFlags_Borders))
            {
                for (int c = 0; c < static_cast<int>(csv_data_.headers.size()); ++c)
                {
                    ImGui::PushID(c);
                    bool sel = is_selected(c);
                    if (ImGui::Checkbox(csv_data_.headers[c].c_str(), &sel))
                        toggle(c);
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();

            // Select All / None helper buttons
            if (ImGui::Button("Select All"))
            {
                csv_selected_y_.clear();
                for (int c = 0; c < static_cast<int>(csv_data_.num_cols); ++c)
                    if (c != csv_col_x_)
                        csv_selected_y_.push_back(c);
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear"))
                csv_selected_y_.clear();

            ImGui::Spacing();
            combo_item("Z Column (optional)", &csv_col_z_, true);

            ImGui::Spacing();

            // Data preview — show first selected Y column
            if (csv_data_.num_rows > 0 && !csv_selected_y_.empty())
            {
                ImGui::TextColored(ImVec4(colors.text_secondary.r,
                                          colors.text_secondary.g,
                                          colors.text_secondary.b,
                                          1.0f),
                                   "Preview (first 5 rows, X + first selected Y):");
                if (ImGui::BeginChild("##csv_preview", ImVec2(0, 90), ImGuiChildFlags_Borders))
                {
                    size_t preview_rows = std::min(csv_data_.num_rows, size_t(5));
                    int    first_y      = csv_selected_y_[0];
                    for (size_t r = 0; r < preview_rows; ++r)
                    {
                        // Show absolute values: column base offset + stored float
                        const bool x_ok =
                            (csv_col_x_ >= 0 && csv_col_x_ < static_cast<int>(csv_data_.num_cols));
                        double xv =
                            x_ok ? static_cast<double>(csv_data_.columns[csv_col_x_][r]) : 0.0;
                        if (x_ok
                            && static_cast<size_t>(csv_col_x_) < csv_data_.column_offsets.size())
                            xv += csv_data_.column_offsets[csv_col_x_];
                        float yv = (first_y >= 0 && first_y < static_cast<int>(csv_data_.num_cols))
                                       ? csv_data_.columns[first_y][r]
                                       : 0.0f;
                        ImGui::Text("  x=%.4f  y=%.4f", xv, yv);
                    }
                }
                ImGui::EndChild();
            }

            ImGui::Spacing();

            // Plot / Cancel buttons
            bool can_plot = (csv_col_x_ >= 0 && csv_col_x_ < static_cast<int>(csv_data_.num_cols)
                             && !csv_selected_y_.empty() && csv_data_.num_rows > 0);

            if (!can_plot)
                ImGui::BeginDisabled();

            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f));
            ImGui::PushStyleColor(
                ImGuiCol_ButtonHovered,
                ImVec4(colors.accent_hover.r, colors.accent_hover.g, colors.accent_hover.b, 1.0f));
            std::string plot_label =
                csv_selected_y_.size() > 1
                    ? "Plot " + std::to_string(csv_selected_y_.size()) + " Series"
                    : "Plot";
            if (ImGui::Button(plot_label.c_str(), ImVec2(140, 32)))
                plot_csv_selection();
            ImGui::PopStyleColor(2);

            if (!can_plot)
                ImGui::EndDisabled();

            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120, 32)))
            {
                csv_dialog_open_ = false;
            }
        }
        else
        {
            // Unreadable / empty file: the error above explains why; offer a way out.
            ImGui::Spacing();
            if (ImGui::Button("Close", ImVec2(120, 32)))
                csv_dialog_open_ = false;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);

    if (!open)
        csv_dialog_open_ = false;
}

bool ImGuiIntegration::plot_csv_selection()
{
    const int ncols = static_cast<int>(csv_data_.num_cols);
    if (!csv_data_loaded_ || csv_col_x_ < 0 || csv_col_x_ >= ncols || csv_selected_y_.empty()
        || csv_data_.num_rows == 0)
        return false;

    if (csv_plot_cb_)
    {
        const std::vector<float>* z_ptr       = nullptr;
        const std::string*        z_label_ptr = nullptr;
        std::string               z_label;
        if (csv_col_z_ >= 0 && csv_col_z_ < ncols)
        {
            z_ptr       = &csv_data_.columns[csv_col_z_];
            z_label     = csv_data_.headers[csv_col_z_];
            z_label_ptr = &z_label;
        }
        // X column base offset (non-zero for datetime/epoch columns)
        const double x_offset = (static_cast<size_t>(csv_col_x_) < csv_data_.column_offsets.size())
                                    ? csv_data_.column_offsets[csv_col_x_]
                                    : 0.0;
        // Sort selected Y columns for deterministic order
        std::vector<int> sorted_y = csv_selected_y_;
        std::sort(sorted_y.begin(), sorted_y.end());
        for (int y_col : sorted_y)
        {
            if (y_col < 0 || y_col >= ncols)
                continue;
            csv_plot_cb_(csv_file_path_,
                         csv_data_.columns[csv_col_x_],
                         csv_data_.columns[y_col],
                         csv_data_.headers[csv_col_x_],
                         csv_data_.headers[y_col],
                         z_ptr,
                         z_label_ptr,
                         x_offset);
        }
    }
    csv_dialog_open_ = false;
    return true;
}

void ImGuiIntegration::draw_custom_transform_dialog()
{
    custom_transform_dialog_.draw();
}

void ImGuiIntegration::draw_plot_overlay_dialog()
{
    plot_overlay_dialog_.set_fonts(font_body_, font_heading_);
    plot_overlay_dialog_.draw();
}

void ImGuiIntegration::draw_cvd_preview_badge()
{
    if (!theme_mgr_ || theme_mgr_->cvd_preview() == ui::CVDType::None || !layout_manager_)
        return;
    const Rect canvas = layout_manager_->canvas_rect();
    if (canvas.w < 1.0f || canvas.h < 1.0f)
        return;

    const auto& c = ui::theme();
    // Top-left of the canvas, clear of the centred figure title and the legend.
    // (Below the figure tab strip of the pane, above the plot area's top edge.)
    ImGui::SetNextWindowPos(ImVec2(canvas.x + ui::tokens::SPACE_3,
                                   canvas.y + SplitPane::PANE_TAB_HEIGHT + ui::tokens::SPACE_1),
                            ImGuiCond_Always);
    // Size to content (also overrides any size request left over this frame).
    ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    // Pill: half the badge height (a huge rounding makes ImGui grow the window).
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,
                        (ImGui::GetTextLineHeight() + 2.0f * ui::tokens::SPACE_1) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_3, ui::tokens::SPACE_1));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::tokens::SPACE_2, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
                          ImVec4(c.bg_elevated.r, c.bg_elevated.g, c.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(c.warning.r, c.warning.g, c.warning.b, 0.8f));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing
        | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (ImGui::Begin("##cvd_preview_badge", nullptr, flags))
    {
        ImGui::TextColored(ImVec4(c.warning.r, c.warning.g, c.warning.b, 1.0f),
                           "%s",
                           ui::icon_str(ui::Icon::Eye));
        ImGui::SameLine();
        ImGui::Text("Color vision preview: %s", ui::cvd_type_label(theme_mgr_->cvd_preview()));
        ImGui::SameLine();
        if (ImGui::SmallButton("Off"))
            theme_mgr_->set_cvd_preview(ui::CVDType::None);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Show the real colours (View > Color Vision Preview)");
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(5);
}

// ─── Axes Right-Click Context Menu ───────────────────────────────────────────

namespace
{
// The axes of `figure` (2D, its twin, or 3D) that holds `series`; null when the figure no
// longer has it.  Only compares pointers, so a series that was removed is safe to pass.
AxesBase* find_series_owner(Figure& figure, const Series* series)
{
    auto holds = [series](const AxesBase* ax)
    {
        if (!ax)
            return false;
        for (const auto& sp : ax->series())
            if (sp.get() == series)
                return true;
        return false;
    };
    for (auto& axp : figure.axes_mut())
    {
        if (!axp)
            continue;
        if (holds(axp.get()))
            return axp.get();
        if (axp->twin() && holds(axp->twin()))
            return axp->twin();
    }
    for (auto& axp : figure.all_axes_mut())
        if (holds(axp.get()))
            return axp.get();
    return nullptr;
}

// Right-click distance (pixels) within which a line counts as the one clicked.
constexpr float kSeriesContextSnapPx = 16.0f;
}   // namespace

void ImGuiIntegration::draw_axes_context_menu(Figure& figure)
{
    if (!input_handler_)
        return;

    // An adapter's series action may add or remove axes, so it runs here, outside the menu.
    if (pending_series_action_ >= 0)
    {
        const auto& action = series_context_actions_[static_cast<size_t>(pending_series_action_)];
        pending_series_action_ = -1;
        if (action.run)
            action.run(pending_series_action_target_);
        pending_series_action_target_ = nullptr;
    }

    // Right-click on a legend entry: the legend records it (its window owns the mouse, so the
    // press below is never armed); open the menu for that series and its axes.
    if (series_context_menu_enabled_ && data_interaction_)
    {
        const auto req = data_interaction_->legend().take_context_request();
        if (req.series && req.axes
            && (!series_context_accepts_ || series_context_accepts_(req.series)))
        {
            context_menu_axes_   = req.axes;
            context_menu_series_ = req.series;
            ImGui::OpenPopup("##axes_context_menu");
        }
    }

    // Detect right-click context intent on PRESS, but only open on RELEASE
    // when there was no drag. This prevents right-drag zoom from spawning a
    // popup that steals the next left click (e.g. first play click after zoom).
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !io.WantCaptureMouse)
    {
        AxesBase* hit       = input_handler_->hit_test_all_axes(static_cast<double>(io.MousePos.x),
                                                          static_cast<double>(io.MousePos.y));
        context_menu_armed_ = (hit != nullptr);
        context_menu_pressed_axes_ = hit;
        context_menu_press_x_      = io.MousePos.x;
        context_menu_press_y_      = io.MousePos.y;
    }

    if (context_menu_armed_)
    {
        constexpr float kContextClickMaxDragPx = 4.0f;
        float           dx                     = io.MousePos.x - context_menu_press_x_;
        float           dy                     = io.MousePos.y - context_menu_press_y_;
        float           dist2                  = dx * dx + dy * dy;

        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)
            && dist2 > kContextClickMaxDragPx * kContextClickMaxDragPx)
        {
            // Became a drag (zoom/pan intent), cancel popup arming.
            context_menu_armed_        = false;
            context_menu_pressed_axes_ = nullptr;
        }
        else if (ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        {
            if (!io.WantCaptureMouse && context_menu_pressed_axes_)
            {
                context_menu_axes_   = context_menu_pressed_axes_;
                context_menu_series_ = nullptr;

                // A line close to the pointer is the series the menu acts on.
                if (series_context_menu_enabled_ && data_interaction_)
                {
                    const auto& np = data_interaction_->nearest_point();
                    if (np.found && np.series && np.distance_px <= kSeriesContextSnapPx
                        && (!series_context_accepts_ || series_context_accepts_(np.series)))
                        context_menu_series_ = const_cast<Series*>(np.series);
                }

                // Auto-select nearest series on right-click only in Select mode
                // so series selection behavior is mode-gated (MATLAB-like).
                // Use select_series_no_toggle() to always select (never deselect).
                // This path handles 3D axes (all_axes) and sets axes_base properly.
                if (data_interaction_ && interaction_mode_ == ToolMode::Select)
                {
                    const auto& np = data_interaction_->nearest_point();
                    if (np.found && np.distance_px <= 40.0f && np.series)
                    {
                        // 2D axes live in figure.axes(), 3D axes in all_axes().
                        auto try_select = [&](AxesBase* axes_ptr, int ax_idx) -> bool
                        {
                            if (!axes_ptr)
                                return false;
                            int s_idx = 0;
                            for (auto& sp : axes_ptr->series())
                            {
                                if (sp.get() == np.series)
                                {
                                    select_series_no_toggle(&figure,
                                                            dynamic_cast<Axes*>(axes_ptr),
                                                            ax_idx,
                                                            sp.get(),
                                                            s_idx);
                                    selection_ctx_.axes_base = axes_ptr;
                                    return true;
                                }
                                s_idx++;
                            }
                            return false;
                        };
                        bool found = false;
                        for (size_t i = 0; !found && i < figure.axes().size(); ++i)
                            found = try_select(figure.axes()[i].get(), static_cast<int>(i));
                        for (size_t i = 0; !found && i < figure.all_axes().size(); ++i)
                            found = try_select(figure.all_axes()[i].get(), static_cast<int>(i));
                    }
                }

                ImGui::OpenPopup("##axes_context_menu");
            }
            context_menu_armed_        = false;
            context_menu_pressed_axes_ = nullptr;
        }
    }

    const auto& colors = ui::theme();

    // Popup styling
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_2, ui::tokens::SPACE_2));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, ui::tokens::RADIUS_LG);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ui::tokens::SPACE_2, ui::tokens::SPACE_1));
    ImGui::PushStyleColor(
        ImGuiCol_PopupBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Border,
        ImVec4(colors.border_subtle.r, colors.border_subtle.g, colors.border_subtle.b, 0.4f));

    if (ImGui::BeginPopup("##axes_context_menu"))
    {
        AxesBase* ax_base = context_menu_axes_;
        if (!ax_base)
        {
            ImGui::EndPopup();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(4);
            return;
        }

        // Determine if this is a 2D or 3D axes
        Axes* ax_2d = dynamic_cast<Axes*>(ax_base);
        auto* ax_3d = dynamic_cast<Axes3D*>(ax_base);

        // 2D axes live in figure.axes(), 3D axes in figure.all_axes(); both
        // are indexed by subplot slot.
        int    axes_idx   = -1;
        size_t axes_count = 0;
        for (size_t i = 0; i < figure.axes().size(); ++i)
        {
            if (!figure.axes()[i])
                continue;
            ++axes_count;
            if (figure.axes()[i].get() == ax_base)
            {
                axes_idx = static_cast<int>(i);
            }
        }
        for (size_t i = 0; i < figure.all_axes().size(); ++i)
        {
            if (!figure.all_axes()[i])
                continue;
            ++axes_count;
            if (figure.all_axes()[i].get() == ax_base)
                axes_idx = static_cast<int>(i);
        }
        std::string axes_label =
            (axes_idx >= 0 && axes_count > 1) ? "Subplot " + std::to_string(axes_idx + 1) : "Axes";
        if (ax_3d)
            axes_label += " (3D)";

        // Build the menu model
        AxesContextMenuState menu_state;
        menu_state.is_3d             = (ax_3d != nullptr);
        menu_state.has_multiple_axes = axis_link_mgr_ && axes_count > 1;
        menu_state.is_linked         = axis_link_mgr_ && ax_2d && axis_link_mgr_->is_linked(ax_2d);
        menu_state.has_series_clipboard = (series_clipboard_ != nullptr);
        // The adapter apps have no inspector and unregister its command.
        menu_state.has_inspector =
            !command_registry_ || command_registry_->find("panel.toggle_inspector");
        // The series items below act on the clicked series; a leftover selection
        // would only repeat them.
        AxesBase* series_owner =
            context_menu_series_ ? find_series_owner(figure, context_menu_series_) : nullptr;
        if (!series_owner)
            context_menu_series_ = nullptr;
        if (selection_ctx_.type == ui::SelectionType::Series && !context_menu_series_)
            menu_state.selected_series = selection_ctx_.selected_series.size();
        if (series_clipboard_ && series_clipboard_->has_data())
            menu_state.clipboard_series = series_clipboard_->count();
        if (ax_2d)
        {
            menu_state.x_log = axis_scale_is_log(ax_2d->xscale());
            menu_state.y_log = axis_scale_is_log(ax_2d->yscale());
        }
        menu_state.legend_visible  = figure.legend().visible;
        menu_state.legend_position = static_cast<int>(figure.legend().position);
        const auto items           = build_axes_context_menu(menu_state, command_registry_);

        // Header
        ImGui::PushFont(font_heading_);
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(colors.text_secondary.r,
                                     colors.text_secondary.g,
                                     colors.text_secondary.b,
                                     0.7f));
        ImGui::TextUnformatted(axes_label.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();

        auto draw_separator = [&colors]()
        {
            ImGui::Dummy(ImVec2(0, 2));
            ImGui::PushStyleColor(ImGuiCol_Separator,
                                  ImVec4(colors.border_subtle.r,
                                         colors.border_subtle.g,
                                         colors.border_subtle.b,
                                         0.3f));
            ImGui::Separator();
            ImGui::PopStyleColor();
            ImGui::Dummy(ImVec2(0, 2));
        };
        draw_separator();

        // Width: widest label + shortcut column
        constexpr float kShortcutGap = 32.0f;
        constexpr float kItemPadX    = 16.0f;
        float           item_w       = 200.0f;
        for (const auto& it : items)
        {
            float w = ImGui::CalcTextSize(it.label.c_str()).x + kItemPadX;
            if (!it.shortcut.empty())
                w += ImGui::CalcTextSize(it.shortcut.c_str()).x + kShortcutGap;
            item_w = std::max(item_w, w);
        }
        const float item_h = ImGui::GetTextLineHeight() + 10.0f;

        // Style for menu items
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_HeaderHovered,
            ImVec4(colors.accent_subtle.r, colors.accent_subtle.g, colors.accent_subtle.b, 0.5f));
        ImGui::PushStyleColor(
            ImGuiCol_HeaderActive,
            ImVec4(colors.accent_muted.r, colors.accent_muted.g, colors.accent_muted.b, 0.7f));
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));

        auto link_all_2d = [&](LinkAxis axis, const char* what)
        {
            for (auto& other : figure.axes_mut())
            {
                if (other && other.get() != ax_2d)
                    axis_link_mgr_->link(ax_2d, other.get(), axis);
            }
            SPECTRA_LOG_INFO(
                "axes_link",
                std::string("Linked ") + what + " of subplot " + std::to_string(axes_idx + 1));
        };

        auto remove_selected_series = [this]()
        {
            // Defer removal so on_frame callbacks (which may hold
            // raw Series& refs, e.g. knob_demo) run safely next frame.
            auto entries = selection_ctx_.selected_series;
            selection_ctx_.clear();
            for (auto& entry : std::ranges::reverse_view(entries))
            {
                AxesBase* owner =
                    entry.axes_base ? entry.axes_base : static_cast<AxesBase*>(entry.axes);
                if (owner && entry.series)
                    defer_series_removal(owner, const_cast<Series*>(entry.series));
            }
        };

        auto copy_selected_series = [this](bool cut)
        {
            if (selection_ctx_.has_multi_selection())
            {
                std::vector<const Series*> list;
                for (const auto& e : selection_ctx_.selected_series)
                    if (e.series)
                        list.push_back(e.series);
                if (cut)
                    series_clipboard_->cut_multi(list);
                else
                    series_clipboard_->copy_multi(list);
            }
            else if (selection_ctx_.series)
            {
                if (cut)
                    series_clipboard_->cut(*selection_ctx_.series);
                else
                    series_clipboard_->copy(*selection_ctx_.series);
            }
        };

        // Series under the right-click: Hide/Show, Rename, Remove.
        if (context_menu_series_)
        {
            auto series_item = [&](const char* label, const char* id, bool danger)
            {
                const ui::Color& tc = danger ? colors.error : colors.text_primary;
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(tc.r, tc.g, tc.b, 1.0f));
                const std::string full = std::string(label) + "##series_ctx_" + id;
                const bool        clicked =
                    ImGui::Selectable(full.c_str(), false, 0, ImVec2(item_w, item_h));
                ImGui::PopStyleColor();
                return clicked;
            };

            const std::string name = fit_label_middle(context_menu_series_->label(),
                                                      item_w,
                                                      LabelFont::Label,
                                                      [](const std::string& t, LabelFont)
                                                      { return ImGui::CalcTextSize(t.c_str()).x; })
                                         .text;
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(colors.text_secondary.r,
                                         colors.text_secondary.g,
                                         colors.text_secondary.b,
                                         0.8f));
            ImGui::TextUnformatted(name.empty() ? "Series" : name.c_str());
            ImGui::PopStyleColor();

            Series* const target = context_menu_series_;
            if (series_item(target->visible() ? "Hide" : "Show", "visible", false))
            {
                ui::log_ui_action("axes_context_menu", "series_visibility", "ok");
                target->visible(!target->visible());
            }
            if (series_item("Rename...", "rename", false))
            {
                ui::log_ui_action("axes_context_menu", "series_rename", "ok");
                std::snprintf(rename_buf_, sizeof(rename_buf_), "%s", target->label().c_str());
                rename_series_    = target;
                rename_requested_ = true;
            }
            // Style of the clicked series, without a trip to the inspector.
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                ImVec2(ui::tokens::SPACE_2, 10.0f + ui::tokens::SPACE_1));
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 1.0f));
            if (theme_mgr_ && ImGui::BeginMenu("Colour##series_ctx_colour"))
            {
                const ui::DataPalette palette =
                    theme_mgr_->displayed_data_palette(figure.style().palette);
                const float sw   = ImGui::GetTextLineHeight() + 4.0f;
                const int   cols = 5;
                for (size_t i = 0; i < palette.colors.size(); ++i)
                {
                    const ui::Color& pc = palette.colors[i];
                    if (i % cols != 0)
                        ImGui::SameLine(0.0f, 4.0f);
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::ColorButton(
                            "##slot",
                            ImVec4(pc.r, pc.g, pc.b, 1.0f),
                            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha,
                            ImVec2(sw, sw)))
                    {
                        ui::log_ui_action("axes_context_menu", "series_colour", "ok");
                        const auto before = ui::capture_series_style(*target);
                        // A palette slot keeps following the theme and palette.
                        target->set_auto_color_index(static_cast<int>(i));
                        ui::push_series_style_undo(undo_manager_,
                                                   *target,
                                                   before,
                                                   ui::capture_series_style(*target),
                                                   inspector_.live_figures());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
                if (ImGui::MenuItem("More..."))
                    show_series_in_inspector(figure, target);
                ImGui::EndMenu();
            }
            if (auto* line = dynamic_cast<LineSeries*>(target))
            {
                if (ImGui::BeginMenu("Width##series_ctx_width"))
                {
                    static constexpr float WIDTHS[] = {0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f};
                    for (float w : WIDTHS)
                    {
                        char label[32];
                        std::snprintf(label, sizeof(label), "%g px", static_cast<double>(w));
                        if (ImGui::MenuItem(label, nullptr, line->width() == w))
                        {
                            ui::log_ui_action("axes_context_menu", "series_width", "ok");
                            const auto before = ui::capture_series_style(*target);
                            line->width(w);
                            ui::push_series_style_undo(undo_manager_,
                                                       *target,
                                                       before,
                                                       ui::capture_series_style(*target),
                                                       inspector_.live_figures());
                        }
                    }
                    ImGui::EndMenu();
                }
            }
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            if (menu_state.has_inspector && series_item("Style...", "style", false))
            {
                ui::log_ui_action("axes_context_menu", "series_style", "ok");
                show_series_in_inspector(figure, target);
            }
            for (size_t i = 0; i < series_context_actions_.size(); ++i)
            {
                const std::string id = "action" + std::to_string(i);
                if (series_item(series_context_actions_[i].label.c_str(), id.c_str(), false))
                {
                    ui::log_ui_action("axes_context_menu", "series_action", "ok");
                    pending_series_action_        = static_cast<int>(i);
                    pending_series_action_target_ = target;
                }
            }
            if (series_item("Remove", "remove", true))
            {
                ui::log_ui_action("axes_context_menu", "series_remove", "ok");
                if (selection_ctx_.type == ui::SelectionType::Series)
                    selection_ctx_.clear();
                // Deferred like every other removal: on_frame callbacks may hold the series.
                defer_series_removal(series_owner, target);
                context_menu_series_ = nullptr;
            }
            draw_separator();
        }

        for (size_t i = 0; i < items.size(); ++i)
        {
            const auto& it = items[i];
            if (it.kind == AxesMenuItemKind::Separator)
            {
                draw_separator();
                continue;
            }

            if (it.kind == AxesMenuItemKind::LinkGroupsInfo)
            {
                // Show which link groups this axes belongs to
                if (!ax_2d || !axis_link_mgr_)
                    continue;
                for (auto gid : axis_link_mgr_->groups_for(ax_2d))
                {
                    const auto* grp = axis_link_mgr_->group(gid);
                    if (!grp)
                        continue;
                    std::string axis_str = (grp->axis == LinkAxis::X)   ? "X"
                                           : (grp->axis == LinkAxis::Y) ? "Y"
                                                                        : "XY";
                    ImU32       grp_col  = IM_COL32(static_cast<uint8_t>(grp->color.r * 255),
                                             static_cast<uint8_t>(grp->color.g * 255),
                                             static_cast<uint8_t>(grp->color.b * 255),
                                             255);

                    ImVec2      cursor = ImGui::GetCursorScreenPos();
                    ImDrawList* dl     = ImGui::GetWindowDrawList();
                    dl->AddCircleFilled(ImVec2(cursor.x + 8, cursor.y + 10), 5.0f, grp_col);
                    ImGui::Dummy(ImVec2(20, 0));
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text,
                                          ImVec4(colors.text_secondary.r,
                                                 colors.text_secondary.g,
                                                 colors.text_secondary.b,
                                                 0.8f));
                    ImGui::Text("%s (%s, %zu axes)",
                                grp->name.c_str(),
                                axis_str.c_str(),
                                grp->members.size());
                    ImGui::PopStyleColor();
                }
                continue;
            }

            if (it.kind == AxesMenuItemKind::Submenu)
            {
                // Same row pitch as the Selectable items around it.
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                    ImVec2(ui::tokens::SPACE_2, 10.0f + ui::tokens::SPACE_1));
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImVec4(colors.text_primary.r,
                                             colors.text_primary.g,
                                             colors.text_primary.b,
                                             1.0f));
                const std::string menu_id = it.label + "##axes_ctx_" + std::to_string(i);
                if (ImGui::BeginMenu(menu_id.c_str()))
                {
                    for (const auto& child : it.children)
                    {
                        if (child.kind == AxesMenuItemKind::Separator)
                        {
                            ImGui::Separator();
                            continue;
                        }
                        if (!ImGui::MenuItem(child.label.c_str(), nullptr, child.checked))
                            continue;
                        ui::log_ui_action("axes_context_menu", child.label.c_str(), "ok");
                        apply_axes_menu_choice(figure, ax_2d, child);
                    }
                    ImGui::EndMenu();
                }
                ImGui::PopStyleColor();
                ImGui::PopStyleVar();
                continue;
            }

            const ui::Color& tc = it.danger ? colors.error : colors.text_primary;
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(tc.r, tc.g, tc.b, 1.0f));
            const std::string id = it.label + "##axes_ctx_" + std::to_string(i);
            const bool clicked   = ImGui::Selectable(id.c_str(), false, 0, ImVec2(item_w, item_h));
            ImGui::PopStyleColor();

            if (!it.shortcut.empty())
            {
                ImVec2 rmin = ImGui::GetItemRectMin();
                ImVec2 rmax = ImGui::GetItemRectMax();
                ImVec2 ts   = ImGui::CalcTextSize(it.shortcut.c_str());
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(rmax.x - ts.x - kItemPadX * 0.5f,
                           rmin.y + (rmax.y - rmin.y - ts.y) * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(colors.text_tertiary.r,
                                                          colors.text_tertiary.g,
                                                          colors.text_tertiary.b,
                                                          1.0f)),
                    it.shortcut.c_str());
            }

            if (!clicked)
                continue;

            ui::log_ui_action("axes_context_menu", it.label.c_str(), "ok");
            switch (it.kind)
            {
                case AxesMenuItemKind::Command:
                    if (command_registry_)
                    {
                        // Scope "active axes" commands (e.g. autofit) to the
                        // axes that was right-clicked.
                        if (input_handler_)
                            input_handler_->set_active_axes_base(ax_base);
                        command_registry_->execute(it.command_id);
                    }
                    break;
                case AxesMenuItemKind::AxesProperties:
                    if (axes_idx >= 0)
                    {
                        selection_ctx_.select_axes(&figure, ax_2d, axes_idx);
                        selection_ctx_.axes_base = ax_base;
                        active_section_          = Section::Axes;
                        open_inspector_panel();
                    }
                    break;
                case AxesMenuItemKind::LinkX:
                    if (ax_2d)
                        link_all_2d(LinkAxis::X, "X-axis");
                    break;
                case AxesMenuItemKind::LinkY:
                    if (ax_2d)
                        link_all_2d(LinkAxis::Y, "Y-axis");
                    break;
                case AxesMenuItemKind::LinkBoth:
                    if (ax_2d)
                        link_all_2d(LinkAxis::Both, "both axes");
                    break;
                case AxesMenuItemKind::Link3D:
                    if (ax_3d)
                    {
                        for (auto& ab : figure.all_axes_mut())
                        {
                            if (auto* other_3d = dynamic_cast<Axes3D*>(ab.get()))
                            {
                                if (other_3d != ax_3d)
                                    axis_link_mgr_->link_3d(ax_3d, other_3d);
                            }
                        }
                        SPECTRA_LOG_INFO(
                            "axes_link",
                            "Linked 3D axes of subplot " + std::to_string(axes_idx + 1));
                    }
                    break;
                case AxesMenuItemKind::UnlinkThis:
                    if (ax_2d)
                        axis_link_mgr_->unlink(ax_2d);
                    if (ax_3d)
                        axis_link_mgr_->remove_from_all_3d(ax_3d);
                    SPECTRA_LOG_INFO("axes_link",
                                     "Unlinked subplot " + std::to_string(axes_idx + 1));
                    break;
                case AxesMenuItemKind::UnlinkAll:
                {
                    // Unlink 2D groups
                    auto groups_copy = axis_link_mgr_->groups();
                    for (auto& [gid, grp] : groups_copy)
                        axis_link_mgr_->remove_group(gid);
                    // Unlink 3D groups
                    for (auto& ab : figure.all_axes_mut())
                    {
                        if (auto* a3 = dynamic_cast<Axes3D*>(ab.get()))
                            axis_link_mgr_->remove_from_all_3d(a3);
                    }
                    axis_link_mgr_->clear_shared_cursor();
                    SPECTRA_LOG_INFO("axes_link", "Unlinked all axes");
                    break;
                }
                case AxesMenuItemKind::CopySeries:
                    copy_selected_series(false);
                    break;
                case AxesMenuItemKind::CutSeries:
                    // Snapshot clipboard data from live series first
                    copy_selected_series(true);
                    remove_selected_series();
                    break;
                case AxesMenuItemKind::DeleteSeries:
                    remove_selected_series();
                    break;
                case AxesMenuItemKind::PasteSeries:
                    series_clipboard_->paste_all(*ax_base);
                    break;
                case AxesMenuItemKind::Separator:
                case AxesMenuItemKind::LinkGroupsInfo:
                case AxesMenuItemKind::Submenu:
                case AxesMenuItemKind::XScale:
                case AxesMenuItemKind::YScale:
                case AxesMenuItemKind::LegendVisible:
                case AxesMenuItemKind::LegendPosition:
                    break;   // submenu choices run through apply_axes_menu_choice()
            }
        }

        ImGui::PopStyleVar();      // SelectableTextAlign
        ImGui::PopStyleColor(3);   // Header, HeaderHovered, HeaderActive

        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(2);   // PopupBg, Border
    ImGui::PopStyleVar(4);     // WindowPadding, PopupRounding, PopupBorderSize, ItemSpacing
}

// A choice of the axes menu's "Y Scale", "X Scale" and "Legend" submenus.
void ImGuiIntegration::apply_axes_menu_choice(Figure& figure, Axes* ax_2d, const AxesMenuItem& item)
{
    switch (item.kind)
    {
        case AxesMenuItemKind::XScale:
        case AxesMenuItemKind::YScale:
        {
            if (!ax_2d)
                return;
            const bool            x_axis = item.kind == AxesMenuItemKind::XScale;
            const AxisScaleResult res =
                set_axis_scale(undo_manager_,
                               *ax_2d,
                               x_axis,
                               item.value == 1 ? ScaleType::Log10 : ScaleType::Linear);
            if (toasts_ && res.non_positive > 0)
                toasts_->warning(non_positive_message(res.non_positive, x_axis),
                                 "A log axis only shows values above zero");
            break;
        }
        case AxesMenuItemKind::LegendVisible:
        case AxesMenuItemKind::LegendPosition:
        {
            const auto before = ui::capture_figure_props(figure);
            if (item.kind == AxesMenuItemKind::LegendVisible)
            {
                figure.legend().visible = !figure.legend().visible;
            }
            else
            {
                figure.legend().position = static_cast<LegendPosition>(item.value);
                figure.legend().visible  = true;
            }
            ui::push_figure_props_undo(undo_manager_,
                                       figure,
                                       before,
                                       ui::capture_figure_props(figure),
                                       inspector_.live_figures());
            break;
        }
        default:
            break;
    }
}

// Show the inspector panel (no-op when it is already visible).
void ImGuiIntegration::open_inspector_panel()
{
    const bool inspector_visible = app_shell_ ? app_shell_->panel_visible("core.inspector")
                                              : layout_manager_->is_inspector_visible();
    if (inspector_visible)
        return;
    if (command_registry_ && command_registry_->find("panel.toggle_inspector"))
    {
        command_registry_->execute("panel.toggle_inspector");
    }
    else
    {
        layout_manager_->set_inspector_visible(true);
        panel_open_ = true;
    }
}

// Select @p series and show its properties in the inspector's Series tab.
void ImGuiIntegration::show_series_in_inspector(Figure& figure, Series* series)
{
    if (!series)
        return;
    auto try_select = [&](AxesBase* axes_ptr, int ax_idx) -> bool
    {
        if (!axes_ptr)
            return false;
        int s_idx = 0;
        for (auto& sp : axes_ptr->series())
        {
            if (sp.get() == series)
            {
                selection_ctx_.select_series(&figure,
                                             dynamic_cast<Axes*>(axes_ptr),
                                             ax_idx,
                                             sp.get(),
                                             s_idx);
                selection_ctx_.axes_base = axes_ptr;
                if (!selection_ctx_.selected_series.empty())
                    selection_ctx_.selected_series[0].axes_base = axes_ptr;
                return true;
            }
            ++s_idx;
        }
        return false;
    };
    bool found = false;
    for (size_t i = 0; !found && i < figure.axes().size(); ++i)
        found = try_select(figure.axes()[i].get(), static_cast<int>(i));
    for (size_t i = 0; !found && i < figure.all_axes().size(); ++i)
        found = try_select(figure.all_axes()[i].get(), static_cast<int>(i));
    if (!found)
        return;
    active_section_ = Section::Series;
    open_inspector_panel();
}

// ─── Axis Link Indicators (colored chain icon on linked axes) ────────────────

void ImGuiIntegration::draw_axis_link_indicators(Figure& figure)
{
    if (!axis_link_mgr_ || axis_link_mgr_->group_count() == 0)
        return;

    ImDrawList* dl = ui::canvas_overlay_draw_list();

    for (auto& axes_ptr : figure.axes())
    {
        if (!axes_ptr)
            continue;
        Axes* ax = axes_ptr.get();
        if (!axis_link_mgr_->is_linked(ax))
            continue;

        const auto& vp        = ax->viewport();
        auto        group_ids = axis_link_mgr_->groups_for(ax);
        if (group_ids.empty())
            continue;

        // Draw one indicator per group in the top-right corner of the axes
        float icon_x = vp.x + vp.w - 8.0f;
        float icon_y = vp.y + 8.0f;

        for (size_t gi = 0; gi < group_ids.size(); ++gi)
        {
            const auto* grp = axis_link_mgr_->group(group_ids[gi]);
            if (!grp)
                continue;

            ImU32 col    = IM_COL32(static_cast<uint8_t>(grp->color.r * 255),
                                 static_cast<uint8_t>(grp->color.g * 255),
                                 static_cast<uint8_t>(grp->color.b * 255),
                                 200);
            ImU32 bg_col = IM_COL32(0, 0, 0, 100);

            float cx = icon_x - gi * 22.0f;
            float cy = icon_y;

            // Background pill
            dl->AddRectFilled(ImVec2(cx - 10, cy - 8), ImVec2(cx + 10, cy + 8), bg_col, 6.0f);

            // Chain link icon (two interlocking circles)
            dl->AddCircle(ImVec2(cx - 2.5f, cy), 4.5f, col, 0, 1.8f);
            dl->AddCircle(ImVec2(cx + 2.5f, cy), 4.5f, col, 0, 1.8f);

            // Axis label below
            std::string axis_str = (grp->axis == LinkAxis::X)   ? "X"
                                   : (grp->axis == LinkAxis::Y) ? "Y"
                                                                : "XY";
            ImVec2      sz       = ImGui::CalcTextSize(axis_str.c_str());
            dl->AddText(ImVec2(cx - sz.x * 0.5f, cy + 10), col, axis_str.c_str());
        }
    }
}

// ── Tearoff preview card rendering (for borderless preview window) ───────────

void ImGuiIntegration::draw_series_rename_popup(Figure& figure)
{
    constexpr const char* kPopup = "Rename Series##series_rename";
    if (rename_requested_)
    {
        rename_requested_ = false;
        ImGui::OpenPopup(kPopup);
    }
    if (!ImGui::BeginPopupModal(kPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        rename_series_ = nullptr;
        return;
    }

    // The series may have been removed while the popup was open.
    if (!rename_series_ || !find_series_owner(figure, rename_series_))
    {
        rename_series_ = nullptr;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool entered = ImGui::InputText("Name",
                                          rename_buf_,
                                          sizeof(rename_buf_),
                                          ImGuiInputTextFlags_EnterReturnsTrue);
    const bool apply   = ImGui::Button("OK") || entered;
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel");
    if (apply || cancel)
    {
        // An empty name would leave the series out of the legend: keep the old one.
        if (apply && rename_buf_[0] != '\0')
            rename_series_->label(rename_buf_);
        rename_series_ = nullptr;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
