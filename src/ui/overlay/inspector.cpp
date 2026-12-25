#ifdef SPECTRA_USE_IMGUI

    #include "inspector.hpp"

    #include <algorithm>
    #include <cmath>
    #include <format>
    #include <imgui.h>
    #include "core/bidi.hpp"
    #include "core/legend_layout.hpp"
    #include <iterator>
    #include <limits>
    #include <numeric>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/camera.hpp>
    #include <spectra/colormap.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>
    #include <spectra/series_image.hpp>
    #include <spectra/style.hpp>
    #include <spectra/series_stats.hpp>
    #include <utility>
    #include <vector>

    #include "core/axis_text_style.hpp"
    #include "ipc/figure_document.hpp"
    #include "ui/commands/axis_scale_actions.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/plot_kind.hpp"
    #include "ui/commands/series_clipboard.hpp"
    #include "ui/commands/style_undo.hpp"
    #include "ui/data/series_statistics.hpp"
    #include "ui/commands/undoable_property.hpp"
    #include "ui/input/axes_selection.hpp"
    #include "ui/overlay/legend_swatch.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/input/input.hpp"
    #include "ui/input/view_history.hpp"
    #include "ui/plot/plot_annotations.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/viewmodel/axes_view_model.hpp"
    #include "ui/viewmodel/series_view_model.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/workspace/plugin_api.hpp"

namespace spectra::ui
{

// ─── Lifecycle ──────────────────────────────────────────────────────────────

void Inspector::set_context(const SelectionContext& ctx)
{
    ctx_ = ctx;
    ctx_.prune();
}

void Inspector::set_fonts(ImFont* body, ImFont* heading, ImFont* title)
{
    font_body_    = body;
    font_heading_ = heading;
    font_title_   = title;
}

void Inspector::edit_drawn(std::string label, const std::function<void()>& change)
{
    if (drawn_figure_)
        spectra::edit(undo_mgr_, *drawn_figure_, std::move(label), change);
    else if (change)
        change();
}

void Inspector::doc_write(const char* label, const std::function<void()>& write)
{
    Figure* fig = drawn_figure_;
    if (!undo_mgr_ || !fig)
    {
        if (write)
            write();
        return;
    }
    Figure*             fig_ptr = fig;
    const LiveFiguresFn live =
        live_figures_ ? live_figures_
                      : LiveFiguresFn([fig_ptr]() { return std::vector<Figure*>{fig_ptr}; });
    if (doc_edit_.open && doc_edit_.figure != fig->instance_id())
    {
        // Another figure's gesture ends here: record it as commit_pending_edits() does.
        if (Figure* other = find_live_figure(live, doc_edit_.figure))
            record_edit(undo_mgr_,
                        *other,
                        std::move(doc_edit_.before),
                        doc_edit_.label,
                        nullptr,
                        &doc_edit_.touched);
        doc_edit_ = {};
    }
    // The gesture's step holds only what its own writes change: another
    // window's ops applied between two writes are not part of it.
    std::vector<uint8_t> pre = ipc::encode_figure_doc(*fig);
    if (!doc_edit_.open)
    {
        doc_edit_.before = pre;
        doc_edit_.open   = true;
        doc_edit_.figure = fig->instance_id();
        doc_edit_.label  = label;
    }
    write();
    std::vector<ipc::SeriesOp> wrote;
    if (ipc::property_ops(*fig, pre, wrote))
        add_prop_keys(wrote, doc_edit_.touched);
}

// ─── Main Draw ──────────────────────────────────────────────────────────────

void Inspector::draw(Figure& figure)
{
    ctx_.prune();
    drawn_figure_     = &figure;
    drawn_this_frame_ = true;
    // An edit of the previous frames ends once its widget was released.
    commit_pending_edits(figure);

    switch (ctx_.type)
    {
        case SelectionType::None:
        case SelectionType::Figure:
            // Default: show figure properties only
            draw_figure_properties(figure);
            break;

        case SelectionType::SeriesBrowser:
        {
            draw_series_browser(figure);
            // After a deselect (Esc, click on empty canvas) keep showing the
            // series that was being edited, so the result can be judged
            // without the selection halo and the edit continued.
            if (last_series_id_ == 0)
                break;
            Figure* fig_ptr = &figure;
            Series* last = find_live_series([fig_ptr]() { return std::vector<Figure*>{fig_ptr}; },
                                            last_series_id_,
                                            nullptr);
            if (!last)
            {
                last_series_id_ = 0;
                break;
            }
            widgets::section_spacing();
            widgets::separator();
            widgets::section_spacing();
            draw_series_properties(*last, 0);
            break;
        }

        case SelectionType::Axes:
            draw_axes_picker(figure);
            if (ctx_.axes)
            {
                draw_axes_properties(*ctx_.axes, ctx_.axes_index);
                draw_axes_legend_section(figure);
            }
            else if (auto* ax3d = dynamic_cast<Axes3D*>(ctx_.axes_base.get()))
            {
                draw_axes3d_properties(*ax3d, ctx_.axes_index);
            }
            break;

        case SelectionType::Series:
            // Always show the series browser so user can Shift+click to multi-select
            draw_series_browser(figure);
            if (ctx_.series)
            {
                widgets::section_spacing();
                widgets::separator();
                widgets::section_spacing();
                last_series_id_ = ctx_.series->instance_id();
                draw_series_properties(*ctx_.series, ctx_.series_index);
            }
            break;
    }

    // Clicks (checkbox, combo item) are complete in the frame they happen.
    commit_pending_edits(figure);

    // Series > Type: replaced after the edits are committed (S2-38).
    if (plot_as_series_id_ != 0)
    {
        const std::uint64_t id = plot_as_series_id_;
        plot_as_series_id_     = 0;
        Figure* fig_ptr        = &figure;
        if (Series* s = find_live_series([fig_ptr]() { return std::vector<Figure*>{fig_ptr}; },
                                         id,
                                         nullptr);
            s && plot_as_fn_)
            plot_as_fn_(*s, plot_as_kind_);
    }
}

// ─── Undo for property edits ────────────────────────────────────────────────

void Inspector::track_series_edit(Series& s, const SeriesStyleState& before)
{
    if (series_edit_.open && series_edit_.id == s.instance_id())
        return;
    if (describe_series_change(before, capture_series_style(s)).empty())
        return;
    series_edit_ = {true, &s, s.instance_id(), before};
}

void Inspector::track_axes_edit(Axes& ax, const AxesPropsState& before)
{
    if (axes_edit_.open && axes_edit_.axes == &ax)
        return;
    if (describe_axes_change(before, capture_axes_props(ax)).empty())
        return;
    axes_edit_ = {true, &ax, before};
}

void Inspector::track_figure_edit(Figure& fig, const FigurePropsState& before)
{
    if (figure_edit_.open && figure_edit_.figure == fig.instance_id())
        return;
    if (describe_figure_change(before, capture_figure_props(fig)).empty())
        return;
    figure_edit_ = {true, fig.instance_id(), before};
}

void Inspector::end_frame(Figure& figure)
{
    if (std::exchange(drawn_this_frame_, false))
        return;
    // Not drawn this frame: its widgets were not submitted, so ImGui no
    // longer holds one active (another panel's widget may be: then the edit
    // waits, as it does while the inspector draws).
    commit_pending_edits(figure);
}

void Inspector::commit_pending_edits(Figure& drawn)
{
    if (!series_edit_.open && !axes_edit_.open && !figure_edit_.open && !doc_edit_.open)
        return;
    // A drag, a focused text field or an open colour picker drag is still one edit.
    if (ImGui::IsAnyItemActive())
        return;
    Figure*             drawn_ptr = &drawn;
    const LiveFiguresFn live =
        live_figures_ ? live_figures_
                      : LiveFiguresFn([drawn_ptr]() { return std::vector<Figure*>{drawn_ptr}; });
    if (series_edit_.open)
    {
        Series* s   = find_live_series(live, series_edit_.id, nullptr);
        Figure* fig = figure_of_series(live, series_edit_.id);
        if (s && fig)
            push_series_style_undo(undo_mgr_,
                                   *fig,
                                   *s,
                                   series_edit_.before,
                                   capture_series_style(*s));
        series_edit_ = {};
    }
    if (axes_edit_.open)
    {
        Axes*   ax  = find_live_axes(live, axes_edit_.axes);
        Figure* fig = figure_of_axes(live, axes_edit_.axes);
        if (ax && fig)
            push_axes_props_undo(undo_mgr_, *fig, *ax, axes_edit_.before, capture_axes_props(*ax));
        axes_edit_ = {};
    }
    if (figure_edit_.open)
    {
        if (Figure* fig = find_live_figure(live, figure_edit_.figure))
            push_figure_props_undo(undo_mgr_,
                                   *fig,
                                   figure_edit_.before,
                                   capture_figure_props(*fig));
        figure_edit_ = {};
    }
    if (doc_edit_.open)
    {
        if (Figure* fig = find_live_figure(live, doc_edit_.figure))
            record_edit(undo_mgr_,
                        *fig,
                        std::move(doc_edit_.before),
                        doc_edit_.label,
                        nullptr,
                        &doc_edit_.touched);
        doc_edit_ = {};
    }
}

void Inspector::draw_scale_field(Axes& ax, bool x_axis)
{
    // Linear / Log cover what people ask for; an axis set to Log2 or Sqrt
    // through the API keeps its entry so the combo shows the truth.
    const ScaleType current = x_axis ? ax.xscale() : ax.yscale();
    const char*     items[4];
    ScaleType       values[4];
    int             count = 0;
    items[count]          = "Linear";
    values[count++]       = ScaleType::Linear;
    items[count]          = "Log";
    values[count++]       = ScaleType::Log10;
    if (current == ScaleType::Log2 || current == ScaleType::Sqrt)
    {
        items[count]    = axis_scale_label(current);
        values[count++] = current;
    }
    int idx = 0;
    for (int i = 0; i < count; ++i)
        if (values[i] == current)
            idx = i;
    if (!widgets::combo_field("Scale", idx, items, count))
        return;
    // No figure drawn: the scale still changes, with no undo step.
    const AxisScaleResult res = set_axis_scale(undo_mgr_, drawn_figure_, ax, x_axis, values[idx]);
    if (toasts_ && res.non_positive > 0)
        toasts_->warning(non_positive_message(res.non_positive, x_axis),
                         "A log axis only shows values above zero");
}

// ─── Second (right) Y axis ──────────────────────────────────────────────────

void Inspector::draw_series_y_axis_field(Series& s)
{
    if (!on_series_y_axis_ || !drawn_figure_)
        return;
    AxesBase* owner = nullptr;
    bool      right = false;
    auto      holds = [&s](const AxesBase& ax)
    {
        return std::any_of(ax.series().begin(),
                           ax.series().end(),
                           [&s](const auto& sp) { return sp.get() == &s; });
    };
    for (auto& ax : drawn_figure_->axes_mut())
    {
        if (!ax)
            continue;
        if (holds(*ax))
            owner = ax.get();
        else if (ax->twin() && holds(*ax->twin()))
        {
            owner = ax->twin();
            right = true;
        }
        if (owner)
            break;
    }
    if (!owner)
        return;   // 3D, or not in this figure
    static const char* const sides[] = {"Left", "Right"};
    int                      side    = right ? 1 : 0;
    if (widgets::combo_field("Y Axis", side, sides, 2) && (side == 1) != right)
        on_series_y_axis_(owner, s, side == 1);
}

void Inspector::draw_right_y_axis_section(Axes& host)
{
    Axes& tw = *host.twin();
    if (!widgets::section_header("RIGHT Y AXIS", &sec_axis_y2_, font_heading_))
        return;
    if (!widgets::begin_animated_section("RIGHT Y AXIS"))
        return;
    const AxesPropsState before = capture_axes_props(tw);
    widgets::begin_group("yaxis2");
    ImGui::PushID(&tw);
    const AxisLimits ylim          = tw.y_limits();
    double           ymin_d        = ylim.min;
    double           ymax_d        = ylim.max;
    bool             yrange_active = false;
    if (widgets::range_field("Range", ymin_d, ymax_d, &yrange_active))
    {
        const AxisLimits old_x = tw.x_limits();
        const AxisLimits old_y = tw.y_limits();
        tw.ylim(ymin_d, ymax_d);
        if (!y2lim_edit_active_)
            ++limits_edit_serial_;
        y2lim_edit_active_ = true;
        if (on_limits_edited_)
            on_limits_edited_(tw,
                              old_x,
                              old_y,
                              "inspector-y2lim:" + std::to_string(limits_edit_serial_));
    }
    if (!yrange_active)
        y2lim_edit_active_ = false;
    draw_scale_field(tw, false);
    std::string ylabel = tw.get_ylabel();
    if (widgets::text_field("Label", ylabel))
        tw.ylabel(ylabel);
    ImGui::PopID();
    widgets::end_group();
    widgets::small_spacing();
    widgets::end_animated_section();
    track_axes_edit(tw, before);
}

// ─── Figure Properties ──────────────────────────────────────────────────────

void Inspector::draw_figure_properties(Figure& fig)
{
    const auto& c = theme();

    // Context title
    if (font_title_)
        ImGui::PushFont(font_title_);
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));
    ImGui::TextUnformatted("Figure");
    ImGui::PopStyleColor();
    if (font_title_)
        ImGui::PopFont();

    widgets::small_spacing();

    // Subtitle with info
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    // 2D and 3D axes (subplot3d() axes live in all_axes() only).
    const FigureCounts counts = figure_counts(fig);
    // "1 plot", not "1 axes" (QA S4-30); "series" is its own plural.
    std::string subtitle = std::format("{} plot{}, {} series",
                                       counts.axes,
                                       counts.axes == 1 ? "" : "s",
                                       counts.series);
    if (counts.reference_lines > 0)
        subtitle += std::format(", {} reference line{}",
                                counts.reference_lines,
                                counts.reference_lines == 1 ? "" : "s");
    ImGui::TextUnformatted(subtitle.c_str());
    ImGui::PopStyleColor();

    const FigurePropsState props_before_style = capture_figure_props(fig);

    widgets::section_spacing();
    widgets::begin_group("fig_suptitle");
    std::string suptitle = fig.suptitle();
    if (widgets::text_field("Figure Title", suptitle, "Add a figure title"))
        fig.suptitle(suptitle);
    widgets::end_group();

    widgets::section_spacing();
    widgets::separator();
    widgets::section_spacing();

    // ── Plot style presets (the style.<name> command pushes its own undo step)
    FigurePropsState props_before = props_before_style;
    if (draw_style_picker(fig))
        props_before = capture_figure_props(fig);

    // ── Background section
    auto& sty = fig.style();
    if (widgets::section_header("BACKGROUND", &sec_appearance_, font_heading_))
    {
        if (widgets::begin_animated_section("BACKGROUND"))
        {
            widgets::begin_group("bg");
            // Show the colour the figure actually renders with.  Until the user picks
            // one the figure follows the theme canvas colour ("auto"); picking sets an
            // override, and "Use theme" returns to auto.
            spectra::Color bg = effective_figure_background(sty, c);
            if (widgets::color_field("Background Color", bg))
            {
                sty.background          = bg;
                sty.background_override = true;
            }
            ImGui::SameLine();
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
            if (sty.background_override)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                if (ImGui::SmallButton("Use theme"))
                    sty.background_override = false;
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Follow the theme's canvas colour again");
            }
            else
            {
                ImGui::TextUnformatted("auto (theme)");
            }
            ImGui::PopStyleColor();
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Margins section
    if (widgets::section_header("LAYOUT", &sec_margins_, font_heading_))
    {
        if (widgets::begin_animated_section("LAYOUT"))
        {
            widgets::begin_group("margins");
            widgets::checkbox_field("Fit Labels", sty.constrained_layout);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(
                    "Constrained layout: margins and gaps grow so tick labels, axis labels\n"
                    "and titles never overlap neighbouring subplots (values below are minimums)");
            widgets::drag_field("Top", sty.margin_top, 0.5f, 0.0f, 200.0f, "%.0f px");
            widgets::drag_field("Bottom", sty.margin_bottom, 0.5f, 0.0f, 200.0f, "%.0f px");
            widgets::drag_field("Left", sty.margin_left, 0.5f, 0.0f, 200.0f, "%.0f px");
            widgets::drag_field("Right", sty.margin_right, 0.5f, 0.0f, 200.0f, "%.0f px");
            widgets::section_spacing();
            widgets::drag_field("H Gap", sty.subplot_hgap, 0.5f, 0.0f, 200.0f, "%.0f px");
            widgets::drag_field("V Gap", sty.subplot_vgap, 0.5f, 0.0f, 200.0f, "%.0f px");
            widgets::drag_field("Min Row H",
                                sty.min_subplot_height,
                                1.0f,
                                0.0f,
                                1000.0f,
                                "%.0f px");
            widgets::section_spacing();
            static constexpr const char* SHARE_ITEMS[] = {"None", "All", "Row", "Column"};
            int                          share_x       = static_cast<int>(fig.share_x());
            if (widgets::combo_field("Share X", share_x, SHARE_ITEMS, 4))
                fig.share_x(static_cast<ShareAxes>(share_x));
            int share_y = static_cast<int>(fig.share_y());
            if (widgets::combo_field("Share Y", share_y, SHARE_ITEMS, 4))
                fig.share_y(static_cast<ShareAxes>(share_y));
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Legend section
    auto& leg = fig.legend();
    if (widgets::section_header("LEGEND", &sec_legend_, font_heading_))
    {
        if (widgets::begin_animated_section("LEGEND"))
        {
            widgets::begin_group("legend");
            draw_legend_basics(leg);

            // 0 means "automatic" (the Label text size): show and edit the
            // effective size; "Auto" returns to it.
            float font_size = legend_layout::layout_font_px(leg);
            if (widgets::drag_field("Font Size", font_size, 0.5f, 6.0f, 32.0f, "%.0f px"))
            {
                leg.font_size = font_size;
            }
            if (leg.font_size > 0.0f)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Auto##legend_font"))
                    leg.font_size = 0.0f;
            }

            float padding = leg.padding;
            if (widgets::drag_field("Padding", padding, 0.5f, 0.0f, 40.0f, "%.0f px"))
            {
                leg.padding = padding;
            }

            // A colour picked here is explicit (pure black included); "Theme"
            // returns to the theme's legend colours.
            // Unset: the swatches show the theme colours the legend is drawn with.
            const auto&    legend_theme = theme();
            spectra::Color bg_color     = leg.bg_color;
            if (!leg.uses_bg_color())
                bg_color = spectra::Color{legend_theme.bg_elevated.r,
                                          legend_theme.bg_elevated.g,
                                          legend_theme.bg_elevated.b,
                                          1.0f};
            if (widgets::color_field("Background", bg_color))
            {
                leg.bg_color     = bg_color;
                leg.has_bg_color = true;
            }
            if (leg.uses_bg_color())
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Theme##legend_bg"))
                {
                    leg.bg_color     = {};
                    leg.has_bg_color = false;
                }
            }

            spectra::Color border_color = leg.border_color;
            if (!leg.uses_border_color())
                border_color = spectra::Color{legend_theme.border_subtle.r,
                                              legend_theme.border_subtle.g,
                                              legend_theme.border_subtle.b,
                                              1.0f};
            if (widgets::color_field("Border", border_color))
            {
                leg.border_color     = border_color;
                leg.has_border_color = true;
            }
            if (leg.uses_border_color())
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("Theme##legend_border"))
                {
                    leg.border_color     = {};
                    leg.has_border_color = false;
                }
            }
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    track_figure_edit(fig, props_before);
}

// Show / Position: shared by the Figure tab's LEGEND section and the Axes tab.
void Inspector::draw_legend_basics(LegendConfig& leg)
{
    // LegendPosition::None is the old "Hidden" position: shown as the
    // checkbox being off, not as a second way to hide the legend.
    bool show_legend = leg.visible && leg.position != LegendPosition::None;
    if (widgets::checkbox_field("Show Legend", show_legend))
    {
        leg.visible = show_legend;
        if (show_legend && leg.position == LegendPosition::None)
            leg.position = LegendPosition::Best;
    }

    static constexpr const char* k_positions[] =
        {"Best", "Top Right", "Top Left", "Bottom Right", "Bottom Left", "Outside Right"};
    static constexpr LegendPosition k_position_values[] = {LegendPosition::Best,
                                                           LegendPosition::TopRight,
                                                           LegendPosition::TopLeft,
                                                           LegendPosition::BottomRight,
                                                           LegendPosition::BottomLeft,
                                                           LegendPosition::OutsideRight};
    int                             pos                 = 0;
    for (int i = 0; i < 6; ++i)
        if (k_position_values[i] == leg.position)
            pos = i;
    if (widgets::combo_field("Position", pos, k_positions, 6))
    {
        leg.position = k_position_values[pos];
    }
}

void Inspector::draw_axes_legend_section(Figure& fig)
{
    // Same open state and animation as the Figure tab's LEGEND section.
    if (!widgets::section_header("LEGEND", &sec_legend_, font_heading_))
        return;
    if (!widgets::begin_animated_section("LEGEND"))
        return;
    const FigurePropsState before = capture_figure_props(fig);
    widgets::begin_group("axes_legend");
    draw_legend_basics(fig.legend());
    widgets::end_group();
    widgets::small_spacing();
    widgets::end_animated_section();
    track_figure_edit(fig, before);
}

// ─── Series Browser ─────────────────────────────────────────────────────────

bool Inspector::draw_style_picker(Figure& fig)
{
    if (!widgets::section_header("STYLE", &sec_plot_style_, font_heading_))
        return false;
    if (!widgets::begin_animated_section("STYLE"))
        return false;
    bool applied = false;
    widgets::begin_group("plot_style");
    // One chip per built-in preset; the active one is highlighted.  Runs the
    // style.<name> command (undoable) when a registry is wired.
    const std::string current = fig.style_name();
    bool              first   = true;
    const float       right   = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const float       scale   = overlay_scale();
    const float       gap     = 4.0f * scale;
    for (const std::string& name : style::available())
    {
        // Wrap the chips onto the next row when this one would not fit.
        const std::string label = style::display_name(name);
        const float       chip_w =
            ImGui::CalcTextSize(label.c_str()).x + tokens::CHIP_PADDING_H * 2.0f * scale;
        if (!first && ImGui::GetItemRectMax().x + gap + chip_w <= right)
            ImGui::SameLine(0.0f, gap);
        first             = false;
        const bool active = (current.empty() ? std::string("default") : current) == name;
        if (widgets::chip(label.c_str(), active))
        {
            const std::string cmd = "style." + name;
            if (!command_registry_ || !command_registry_->execute(cmd))
            {
                // No registry wired (or the command refused): push the same
                // undo step the style.<name> command pushes (no step, only
                // the apply, when there is no undo manager).
                if (const StyleSheet* st = style::find(name))
                    undoable_apply_style(undo_mgr_, fig, *st);
                else
                    fig.apply_style(name);
            }
            applied = true;
        }
        // The display name, above the chip: a tooltip at the pointer covered
        // the chip row below and ran off the window edge (QA S4-28).
        if (ImGui::IsItemHovered())
            widgets::item_tooltip_above(
                std::format("Apply the {} plot style to this figure", label).c_str());
    }
    if (widgets::button_field("Reset to Defaults"))
    {
        // As a new figure: the preset "Default" covers what the other presets
        // set on the plots (grid, borders, ticks, text), then the user's own
        // plot defaults.
        spectra::edit(undo_mgr_,
                      fig,
                      "Reset figure style to defaults",
                      [&]
                      {
                          fig.style()  = FigureStyle{};
                          fig.legend() = LegendConfig{};
                          fig.apply_style("default");
                          if (new_figure_style_)
                              new_figure_style_(fig);
                      });
        applied = true;   // its own step: the panel's edit starts after it
    }
    if (ImGui::IsItemHovered())
        widgets::item_tooltip_above("Style, background, layout and legend of a new figure");
    widgets::end_group();
    widgets::small_spacing();
    widgets::end_animated_section();
    return applied;
}

void Inspector::draw_series_browser(Figure& fig)
{
    const auto& c     = theme();
    const float scale = overlay_scale();

    // ── Header strip: Surface-2 background, uppercase tracking, hairline divider ──
    {
        ImVec2      header_min = ImGui::GetCursorScreenPos();
        float       avail_w    = ImGui::GetContentRegionAvail().x;
        float       header_h   = tokens::INSPECTOR_HEADER_H * scale;
        ImVec2      header_max = ImVec2(header_min.x + avail_w, header_min.y + header_h);
        ImDrawList* dl         = ImGui::GetWindowDrawList();

        // Surface-2 background
        dl->AddRectFilled(header_min,
                          header_max,
                          ImGui::ColorConvertFloat4ToU32(
                              ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.5f)),
                          0.0f);

        // Bottom hairline
        dl->AddLine(ImVec2(header_min.x, header_max.y),
                    ImVec2(header_max.x, header_max.y),
                    ImGui::ColorConvertFloat4ToU32(
                        ImVec4(c.border_subtle.r, c.border_subtle.g, c.border_subtle.b, 0.4f)),
                    1.0f);

        // Uppercase label with letter-spacing feel
        ImGui::SetCursorScreenPos(
            ImVec2(header_min.x + tokens::ROW_PADDING_H * scale,
                   header_min.y + (header_h - ImGui::GetTextLineHeight()) * 0.5f));
        if (font_heading_)
            ImGui::PushFont(font_heading_);
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
        ImGui::TextUnformatted("SERIES");
        ImGui::PopStyleColor();
        if (font_heading_)
            ImGui::PopFont();

        // Advance cursor past header
        ImGui::SetCursorScreenPos(
            ImVec2(header_min.x, header_max.y + tokens::ROW_PADDING_V * scale));
        ImGui::Dummy(ImVec2(0, 0));
    }

    // Paste button (shown when clipboard has data)
    if (clipboard_ && clipboard_->has_data())
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_ButtonHovered,
            ImVec4(c.accent_subtle.r, c.accent_subtle.g, c.accent_subtle.b, 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(c.accent.r, c.accent.g, c.accent.b, c.accent.a));

        ImFont* icf = icon_font(tokens::ICON_SM);
        if (icf)
            ImGui::PushFont(icf);
        size_t      clip_n = clipboard_->count();
        std::string paste_lbl =
            std::string(icon_str(Icon::Duplicate))
            + (clip_n > 1 ? "  Paste " + std::to_string(clip_n) + " Series" : "  Paste");
        if (ImGui::Button(paste_lbl.c_str(),
                          ImVec2(ImGui::GetContentRegionAvail().x, 24.0f * scale)))
        {
            // Paste into selected axes if available, else first axes
            AxesBase* target = nullptr;
            if (ctx_.type == SelectionType::Series || ctx_.type == SelectionType::Axes)
                target = ctx_.axes_base.get() ? ctx_.axes_base.get()
                                              : static_cast<AxesBase*>(ctx_.axes.get());
            if (!target)
            {
                if (!fig.all_axes().empty())
                {
                    for (auto& ab : fig.all_axes_mut())
                        if (ab)
                        {
                            target = ab.get();
                            break;
                        }
                }
                if (!target)
                {
                    for (auto& ax : fig.axes_mut())
                        if (ax)
                        {
                            target = ax.get();
                            break;
                        }
                }
            }
            if (target)
            {
                // Through the series operations (one undo step, told to the
                // structure hooks) when the integration set them up.
                if (paste_series_)
                    paste_series_(*target);
                else
                    clipboard_->paste_all(*target);
            }
        }
        if (icf)
            ImGui::PopFont();
        ImGui::PopStyleColor(3);
        widgets::small_spacing();
    }

    // ── Multi-select bulk action bar ──
    // Shown when 2+ series are selected; replaces per-row buttons for selected rows.
    bool multi_sel = ctx_.has_multi_selection();
    if (multi_sel && clipboard_)
    {
        size_t      n       = ctx_.selected_count();
        const auto& c2      = c;
        ImDrawList* dl      = ImGui::GetWindowDrawList();
        float       avail   = ImGui::GetContentRegionAvail().x;
        const float bar_h   = 28.0f * scale;
        const float pad_h   = 6.0f * scale;
        const float gap     = 4.0f * scale;
        const float gap_txt = 3.0f * scale;   // icon → label
        float       btn_w   = (avail - pad_h * 2 - gap * 2) / 3.0f;
        ImVec2      bar_min = ImGui::GetCursorScreenPos();
        ImVec2      bar_max = ImVec2(bar_min.x + avail, bar_min.y + bar_h);

        // Subtle surface background
        dl->AddRectFilled(bar_min,
                          bar_max,
                          ImGui::ColorConvertFloat4ToU32(
                              ImVec4(c2.bg_tertiary.r, c2.bg_tertiary.g, c2.bg_tertiary.b, 0.6f)),
                          tokens::RADIUS_MD * scale);

        ImFont* icf     = icon_font(tokens::ICON_SM);
        ImFont* fnt     = icf ? icf : ImGui::GetFont();
        float   gsz     = tokens::ICON_SM * scale;
        ImU32   hov_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(c2.accent_subtle.r, c2.accent_subtle.g, c2.accent_subtle.b, 0.5f));

        // Helper: draw a labeled icon button inside the bar
        auto bulk_btn = [&](const char* id,
                            const char* glyph,
                            const char* label_suffix,
                            ImVec2      pos,
                            ImVec4      txt_col) -> bool
        {
            ImVec2 bmax(pos.x + btn_w, pos.y + bar_h);
            ImGui::SetCursorScreenPos(pos);
            bool clicked = ImGui::InvisibleButton(id, ImVec2(btn_w, bar_h));
            bool hovered = ImGui::IsItemHovered();
            if (hovered)
                dl->AddRectFilled(pos, bmax, hov_col, tokens::RADIUS_SM * scale);

            // Icon
            ImVec2 tsz     = fnt->CalcTextSizeA(gsz, FLT_MAX, 0.0f, glyph);
            float  cy2     = pos.y + bar_h * 0.5f;
            float  total_w = tsz.x + gap_txt + ImGui::CalcTextSize(label_suffix).x;
            float  tx      = pos.x + (btn_w - total_w) * 0.5f;
            ImU32  col     = ImGui::ColorConvertFloat4ToU32(
                hovered ? ImVec4(txt_col.x, txt_col.y, txt_col.z, 1.0f) : txt_col);
            dl->AddText(fnt, gsz, ImVec2(tx, cy2 - gsz * 0.5f + 1.0f), col, glyph);

            // Text label
            ImGui::SetCursorScreenPos(
                ImVec2(tx + tsz.x + gap_txt, cy2 - ImGui::GetTextLineHeight() * 0.5f));
            ImGui::PushStyleColor(
                ImGuiCol_Text,
                ImVec4(txt_col.x, txt_col.y, txt_col.z, hovered ? 1.0f : txt_col.w));
            ImGui::TextUnformatted(label_suffix);
            ImGui::PopStyleColor();

            return clicked;
        };

        const std::string copy_lbl = std::format("Copy {}", n);
        const std::string cut_lbl  = std::format("Cut {}", n);
        const std::string del_lbl  = std::format("Delete {}", n);

        ImVec4 muted(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, 0.75f);
        ImVec4 red = to_imvec4(c.error, 0.85f);

        float bx = bar_min.x + pad_h;

        // Copy all selected
        if (bulk_btn("##bulk_cp",
                     icon_str(Icon::Copy),
                     copy_lbl.c_str(),
                     ImVec2(bx, bar_min.y),
                     muted))
        {
            std::vector<const Series*> to_copy;
            for (const auto& e : ctx_.selected_series)
            {
                const Series* s = e.series;
                if (s)
                    to_copy.push_back(s);
            }
            clipboard_->copy_multi(to_copy);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Copy all selected series");

        // Cut all selected
        struct PendingCutEntry
        {
            AxesBase* axes;
            Series*   series;
        };
        std::vector<PendingCutEntry> pending_cuts;
        if (bulk_btn("##bulk_ct",
                     icon_str(Icon::Scissors),
                     cut_lbl.c_str(),
                     ImVec2(bx + btn_w + gap, bar_min.y),
                     muted))
        {
            std::vector<const Series*> to_cut;
            for (const auto& e : ctx_.selected_series)
            {
                Series*   s  = e.series;
                AxesBase* ab = e.axes_base;
                if (s && ab)
                {
                    to_cut.push_back(s);
                    pending_cuts.push_back({ab, s});
                }
            }
            clipboard_->cut_multi(to_cut);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Cut all selected series");

        // Delete all selected
        std::vector<PendingCutEntry> pending_deletes;
        if (bulk_btn("##bulk_dl",
                     icon_str(Icon::Trash),
                     del_lbl.c_str(),
                     ImVec2(bx + (btn_w + gap) * 2, bar_min.y),
                     red))
        {
            for (const auto& e : ctx_.selected_series)
            {
                Series*   s  = e.series;
                AxesBase* ab = e.axes_base;
                if (s && ab)
                    pending_deletes.push_back({ab, s});
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Delete all selected series");

        // Advance cursor past the bar
        ImGui::SetCursorScreenPos(ImVec2(bar_min.x, bar_max.y));
        widgets::small_spacing();

        // Apply the pending cuts/deletes (safe: done before series iteration):
        // everything one click removes goes out as ONE undo step
        // (edit_structure), each series taken out as the row's remove does.
        if (!pending_cuts.empty() || !pending_deletes.empty())
        {
            const bool                          cut     = !pending_cuts.empty();
            const std::vector<PendingCutEntry>& entries = cut ? pending_cuts : pending_deletes;
            // Named as the series.cut / series.delete commands name their step.
            const std::string description =
                entries.size() > 1
                    ? std::format("{} {} series", cut ? "Cut" : "Delete", entries.size())
                    : std::string(cut ? "Cut series" : "Delete series");
            auto take_out = [&](StructureChange& c, const PendingCutEntry& pe)
            {
                // The index is found now: an earlier removal shifted the list.
                auto&  sv = pe.axes->series_mut();
                size_t at = sv.size();
                for (size_t i = 0; i < sv.size(); ++i)
                    if (sv[i].get() == pe.series)
                    {
                        at = i;
                        break;
                    }
                if (at == sv.size())
                    return;
                keep_samples(*pe.series);   // the undo's Create holds them
                if (on_series_deleted_)
                    on_series_deleted_(*pe.axes, *pe.series, false);
                if (defer_removal_)
                {
                    defer_removal_(pe.axes, pe.series);
                    c.leaving.push_back(pe.series);
                }
                else
                    pe.axes->remove_series(at);
            };
            if (undo_mgr_ && drawn_figure_)
                edit_structure(undo_mgr_,
                               *drawn_figure_,
                               description,
                               [&](StructureChange& c)
                               {
                                   for (const auto& pe : entries)
                                       take_out(c, pe);
                               });
            else
            {
                StructureChange none;
                for (const auto& pe : entries)
                    take_out(none, pe);
            }
            ctx_.clear();
        }
    }

    // Helper lambda to draw series rows for any axes (2D or 3D)
    auto draw_axes_series = [&](AxesBase* ax_base, int ax_idx)
    {
        int s_idx = 0;
        for (auto& s : ax_base->series_mut())
        {
            // Reference lines are listed under the axes' Reference Lines.
            if (!s || s->is_reference_line())
            {
                s_idx++;
                continue;
            }
            ImGui::PushID(ax_idx * 1000 + s_idx);

            const char* name    = s->label().empty() ? "Unnamed" : s->label().c_str();
            bool        unnamed = s->label().empty();
            float       row_h   = tokens::SERIES_ROW_HEIGHT * scale;
            ImVec2      row_min = ImGui::GetCursorScreenPos();
            float       avail_w = ImGui::GetContentRegionAvail().x;
            ImVec2      row_max = ImVec2(row_min.x + avail_w, row_min.y + row_h);

            // Subtle hover background (Surface+1)
            bool row_hovered = ImGui::IsMouseHoveringRect(row_min, row_max);
            if (row_hovered)
            {
                ImGui::GetWindowDrawList()->AddRectFilled(
                    row_min,
                    row_max,
                    ImGui::ColorConvertFloat4ToU32(
                        ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.4f)),
                    tokens::RADIUS_MD * scale);
            }

            // ── Absolute layout anchors ──
            // All elements positioned from row_min using fixed X offsets (at 100 % UI scale).
            // Row:  [8px pad | 12px dot | 8px | 24px eye | 10px | name .... | 24+2+24+2+24 btns |
            // 8px]
            const float pad_l     = 8.0f * scale;
            const float dot_sz    = 12.0f * scale;
            const float gap_1     = 8.0f * scale;   // dot → eye
            const float eye_w     = 24.0f * scale;
            const float gap_2     = 10.0f * scale;   // eye → name
            const float btn_w     = 24.0f * scale;
            const float btn_h     = 24.0f * scale;
            const float btn_gap   = 4.0f * scale;
            const float pad_r     = 8.0f * scale;
            const float cluster_w = btn_w * 3 + btn_gap * 2;

            float x_dot  = row_min.x + pad_l;
            float x_eye  = x_dot + dot_sz + gap_1;
            float x_name = x_eye + eye_w + gap_2;
            float x_btns = row_max.x - cluster_w - pad_r;
            float name_w = x_btns - x_name - 4.0f * scale;
            float cy     = row_min.y + row_h * 0.5f;   // vertical center

            bool is_selected = (ctx_.type == SelectionType::Series && ctx_.is_selected(*s));

            // ── Selection border (rounded, not filled) ──
            if (is_selected)
            {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRect(ImVec2(row_min.x + 2.0f, row_min.y + 2.0f),
                            ImVec2(row_max.x - 2.0f, row_max.y - 2.0f),
                            ImGui::ColorConvertFloat4ToU32(
                                ImVec4(c.accent.r, c.accent.g, c.accent.b, 0.7f)),
                            tokens::RADIUS_MD * scale,
                            0,
                            1.5f * scale);
            }

            // ── Color dot (drawn directly, no Dummy) ──
            {
                const auto& sc    = s->color();
                ImU32       col   = ImGui::ColorConvertFloat4ToU32(ImVec4(sc.r, sc.g, sc.b, sc.a));
                float       dot_y = cy - dot_sz * 0.5f;
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x_dot, dot_y),
                                                          ImVec2(x_dot + dot_sz, dot_y + dot_sz),
                                                          col,
                                                          tokens::RADIUS_SM * scale);
            }

            // ── Visibility toggle ──
            bool        vis      = s->visible();
            const char* eye_icon = vis ? icon_str(Icon::Eye) : icon_str(Icon::EyeOff);
            ImFont*     icon_f   = icon_font(tokens::ICON_SM);

            // Use InvisibleButton for the hitbox, draw icon manually centered
            ImGui::SetCursorScreenPos(ImVec2(x_eye, cy - eye_w * 0.5f));
            bool eye_clicked = ImGui::InvisibleButton("##eye", ImVec2(eye_w, eye_w));
            bool eye_hovered = ImGui::IsItemHovered();
            if (eye_clicked)
            {
                const SeriesStyleState eye_before = capture_series_style(*s);
                if (figure_vm_)
                    figure_vm_->get_or_create_series_vm(s.get()).set_visible(!vis);
                else
                    s->visible(!vis);
                push_series_style_undo(undo_mgr_, fig, *s, eye_before, capture_series_style(*s));
            }

            // Draw icon text centered within the button rect
            {
                ImDrawList* dl       = ImGui::GetWindowDrawList();
                ImVec4      icon_col = vis ? ImVec4(c.text_secondary.r,
                                               c.text_secondary.g,
                                               c.text_secondary.b,
                                               eye_hovered ? 1.0f : 0.7f)
                                           : ImVec4(c.text_tertiary.r,
                                               c.text_tertiary.g,
                                               c.text_tertiary.b,
                                               eye_hovered ? 0.7f : 0.35f);
                ImFont*     fnt      = icon_f ? icon_f : ImGui::GetFont();
                float       glyph_sz = tokens::ICON_SM * scale;
                ImVec2      tsz      = fnt->CalcTextSizeA(glyph_sz, FLT_MAX, 0.0f, eye_icon);
                ImVec2      tpos(x_eye + (eye_w - tsz.x) * 0.5f, cy - glyph_sz * 0.5f + 1.0f);
                dl->AddText(fnt,
                            glyph_sz,
                            tpos,
                            ImGui::ColorConvertFloat4ToU32(icon_col),
                            eye_icon);
            }

            // ── Series name (InvisibleButton + manual draw) ──
            float text_h = ImGui::GetTextLineHeight();
            ImGui::SetCursorScreenPos(ImVec2(x_name, cy - text_h * 0.5f));
            ImGui::InvisibleButton("##name", ImVec2(name_w, text_h + 4.0f * scale));
            bool name_clicked = ImGui::IsItemClicked(0);

            if (name_clicked)
            {
                if (ImGui::GetIO().KeyShift)
                {
                    ctx_.toggle_series(&fig,
                                       dynamic_cast<Axes*>(ax_base),
                                       ax_base,
                                       ax_idx,
                                       s.get(),
                                       s_idx);
                }
                else if (is_selected)
                {
                    ctx_.clear();
                }
                else
                {
                    ctx_.select_series(&fig, dynamic_cast<Axes*>(ax_base), ax_idx, s.get(), s_idx);
                    ctx_.axes_base = ax_base;
                    if (!ctx_.selected_series.empty())
                        ctx_.selected_series[0].axes_base = ax_base;
                }
            }

            // Draw name text clipped strictly before the action button cluster
            {
                ImVec4 text_col =
                    is_selected ? ImVec4(c.accent.r, c.accent.g, c.accent.b, 1.0f)
                    : unnamed
                        ? ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, 0.7f)
                        : ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, 1.0f);
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->PushClipRect(ImVec2(x_name, row_min.y),
                                 ImVec2(std::max(x_name, x_name + name_w), row_max.y),
                                 true);
                dl->AddText(ImGui::GetFont(),
                            ImGui::GetFontSize(),
                            ImVec2(x_name, cy - text_h * 0.5f),
                            ImGui::ColorConvertFloat4ToU32(text_col),
                            visual_order(name).c_str());
                dl->PopClipRect();
            }

            // Drag source: start dragging this series row
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
            {
                struct DragPayload
                {
                    AxesBase* axes;
                    int       index;
                };
                DragPayload payload{ax_base, s_idx};
                ImGui::SetDragDropPayload("SERIES_REORDER", &payload, sizeof(payload));
                ImGui::TextUnformatted(name);
                ImGui::EndDragDropSource();
            }
            // Drop target: accept a dragged series and schedule reorder
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SERIES_REORDER"))
                {
                    struct DragPayload
                    {
                        AxesBase* axes;
                        int       index;
                    };
                    auto src = *static_cast<const DragPayload*>(pl->Data);
                    if (src.axes == ax_base && src.index != s_idx)
                    {
                        pending_move_.axes = ax_base;
                        pending_move_.from = src.index;
                        pending_move_.to   = s_idx;
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // ── Action buttons: Copy / Cut / Delete ──
            // In multi-select mode, selected rows defer to the bulk action bar above.
            // Use InvisibleButton + manual draw so hover rect exactly matches the icon rect.
            if (clipboard_ && !(multi_sel && is_selected))
            {
                float       btn_y   = cy - btn_h * 0.5f;
                ImFont*     icf     = icon_font(tokens::ICON_SM);
                ImFont*     fnt     = icf ? icf : ImGui::GetFont();
                float       gsz     = tokens::ICON_SM * scale;
                ImDrawList* dl      = ImGui::GetWindowDrawList();
                ImU32       hov_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.accent_subtle.r, c.accent_subtle.g, c.accent_subtle.b, 0.45f));

                // Helper: draw one icon button, returns true if clicked
                auto icon_btn =
                    [&](const char* id, const char* glyph, ImVec2 pos, ImVec4 normal_col) -> bool
                {
                    ImGui::SetCursorScreenPos(pos);
                    bool clicked = ImGui::InvisibleButton(id, ImVec2(btn_w, btn_h));
                    bool hovered = ImGui::IsItemHovered();
                    if (removal_guard_)
                    {
                        const ImVec2 m = ImGui::GetIO().MousePos;
                        if (std::fabs(m.x - removal_guard_x_) > 2.0f
                            || std::fabs(m.y - removal_guard_y_) > 2.0f)
                            removal_guard_ = false;
                        else
                            clicked = false;
                    }
                    if (hovered)
                        dl->AddRectFilled(pos,
                                          ImVec2(pos.x + btn_w, pos.y + btn_h),
                                          hov_col,
                                          tokens::RADIUS_SM * scale);
                    ImVec4 col = hovered ? ImVec4(normal_col.x, normal_col.y, normal_col.z, 1.0f)
                                         : normal_col;
                    ImVec2 tsz = fnt->CalcTextSizeA(gsz, FLT_MAX, 0.0f, glyph);
                    ImVec2 tpos(pos.x + (btn_w - tsz.x) * 0.5f,
                                pos.y + (btn_h - gsz) * 0.5f + 1.0f);
                    dl->AddText(fnt, gsz, tpos, ImGui::ColorConvertFloat4ToU32(col), glyph);
                    return clicked;
                };

                ImVec4 muted(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, 0.65f);
                ImVec4 red = to_imvec4(c.error, 0.75f);

                // Remove this row's series as one undo step; undo puts it back
                // at its place in the list.  Returns the undo count after the
                // push (0 without an undo manager).
                auto remove_row = [&](const char* description) -> size_t
                {
                    Series*      deleted = s.get();
                    const size_t at      = static_cast<size_t>(s_idx);
                    // Taken out as one undo step by node ID (edit_structure()); a removal
                    // deferred to the frame end leaves the series listed until then.
                    const auto take_out = [&](StructureChange& c)
                    {
                        keep_samples(*deleted);   // the undo's Create holds them
                        if (on_series_deleted_)
                            on_series_deleted_(*ax_base, *deleted, false);
                        if (defer_removal_)
                        {
                            defer_removal_(ax_base, deleted);
                            c.leaving.push_back(deleted);
                        }
                        else
                            ax_base->remove_series(at);
                    };
                    if (undo_mgr_ && drawn_figure_)
                        edit_structure(undo_mgr_, *drawn_figure_, description, take_out);
                    else
                    {
                        StructureChange none;
                        take_out(none);
                    }
                    // A click right after a removal lands on the row that moved
                    // up: ignore it until the pointer moves (QA S4-32).
                    removal_guard_   = true;
                    removal_guard_x_ = ImGui::GetIO().MousePos.x;
                    removal_guard_y_ = ImGui::GetIO().MousePos.y;
                    return undo_mgr_ ? undo_mgr_->undo_count() : 0;
                };

                // Copy
                const std::string copy_id = std::format("##cp{}_{}", ax_idx, s_idx);
                if (icon_btn(copy_id.c_str(), icon_str(Icon::Copy), ImVec2(x_btns, btn_y), muted))
                    clipboard_->copy(*s);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Copy");

                // Cut (scissors) — undoable
                const std::string cut_id = std::format("##ct{}_{}", ax_idx, s_idx);
                if (icon_btn(cut_id.c_str(),
                             icon_str(Icon::Scissors),
                             ImVec2(x_btns + btn_w + btn_gap, btn_y),
                             muted))
                {
                    Series* deleted = s.get();
                    clipboard_->cut(*deleted);
                    remove_row("Cut series");
                    ctx_.clear();
                    ImGui::PopID();
                    break;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Cut (Ctrl+Z undoes)");

                // Delete — undoable
                const std::string del_id = std::format("##dl{}_{}", ax_idx, s_idx);
                if (icon_btn(del_id.c_str(),
                             icon_str(Icon::Trash),
                             ImVec2(x_btns + (btn_w + btn_gap) * 2, btn_y),
                             red))
                {
                    Series*           deleted = s.get();
                    const std::string name    = deleted->label().empty()
                                                    ? std::string("series")
                                                    : "\"" + deleted->label() + "\"";
                    const size_t      n       = remove_row("Delete series");
                    if (toasts_)
                    {
                        // Undo from the toast too, while the deletion is
                        // still the last step.
                        const auto id = toasts_->info("Deleted " + name, "Ctrl+Z undoes it");
                        if (undo_mgr_ && n > 0)
                            toasts_->set_action(
                                id,
                                "Undo",
                                [undo = undo_mgr_, n]()
                                {
                                    if (undo->undo_count() == n
                                        && undo->undo_description() == "Delete series")
                                        undo->undo();
                                });
                    }
                    if (ctx_.series == deleted)
                        ctx_.clear();
                    ImGui::PopID();
                    break;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Delete (Ctrl+Z undoes)");
            }

            // Advance cursor to next row
            ImGui::SetCursorScreenPos(ImVec2(row_min.x, row_max.y));
            ImGui::Dummy(ImVec2(0, 0));

            ImGui::PopID();
            s_idx++;
        }
    };

    // Iterate all axes (2D + 3D + twinx() secondary Y axes) with subplot headers when > 1 axes.
    int        ax_idx         = 0;
    const bool multi_axes     = (fig.all_axes().size() > 1) || (fig.axes().size() > 1);
    auto       draw_with_twin = [&](AxesBase* ax_base, int idx)
    {
        if (!ax_base)
            return;
        if (multi_axes && !ax_base->series().empty())
        {
            const std::string hdr = std::format("Axes {}", idx + 1);
            widgets::separator_label(hdr.c_str(), font_heading_);
        }
        draw_axes_series(ax_base, idx);
        if (auto* ax2d = dynamic_cast<Axes*>(ax_base);
            ax2d && ax2d->twin() && !ax2d->twin()->series().empty())
        {
            const std::string thdr = std::format("Axes {} [Right Y]", idx + 1);
            widgets::separator_label(thdr.c_str(), font_heading_);
            draw_axes_series(ax2d->twin(), idx + 100);
        }
    };
    if (!fig.all_axes().empty())
    {
        for (auto& ax_base : fig.all_axes_mut())
        {
            draw_with_twin(ax_base.get(), ax_idx);
            ax_idx++;
        }
    }
    else
    {
        for (auto& ax : fig.axes_mut())
        {
            draw_with_twin(ax.get(), ax_idx);
            ax_idx++;
        }
    }

    // Apply deferred series reorder (safe: iteration is complete).  Axes
    // destroyed meanwhile (the handle went null): drop the pending move.
    if (pending_move_.from >= 0 && pending_move_.to >= 0)
    {
        if (AxesBase* ax = pending_move_.axes.get())
        {
            const size_t from = static_cast<size_t>(pending_move_.from);
            const size_t to   = static_cast<size_t>(pending_move_.to);
            const auto   move = [ax, from, to] { ax->move_series(from, to); };
            // One undo step by node ID: undo puts the series back in order.
            if (undo_mgr_ && drawn_figure_)
                edit_structure(undo_mgr_,
                               *drawn_figure_,
                               "Reorder series",
                               [&](StructureChange&) { move(); });
            else
                move();
        }
        pending_move_ = {};
    }
}

// ─── Axes Properties ────────────────────────────────────────────────────────

void Inspector::draw_axes_properties(Axes& ax, int index)
{
    const auto& c = theme();

    // Context title
    if (font_title_)
        ImGui::PushFont(font_title_);
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));
    const std::string title = std::format("Axes {}", index + 1);
    ImGui::TextUnformatted(title.c_str());
    const float title_bottom = ImGui::GetItemRectMax().y;
    ImGui::PopStyleColor();
    if (font_title_)
        ImGui::PopFont();

    // Subtitle on the title's line (bottom-aligned): the header took ~100 px
    // above the fields, too much in a 720 px window (QA S4-24).
    ImGui::SameLine(0.0f, tokens::SPACE_3 * overlay_scale());
    ImGui::SetCursorScreenPos(
        ImVec2(ImGui::GetCursorScreenPos().x, title_bottom - ImGui::GetTextLineHeight()));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    const std::string sub = std::format("{} series", ax.series().size());
    ImGui::TextUnformatted(sub.c_str());
    ImGui::PopStyleColor();

    const AxesPropsState props_before = capture_axes_props(ax);

    widgets::section_spacing();
    widgets::begin_group("axes_title");
    std::string ax_title = ax.get_title();
    if (widgets::text_field("Title", ax_title, "Add a title"))
    {
        ax.title(ax_title);
    }
    widgets::end_group();

    widgets::section_spacing();
    widgets::separator();
    widgets::section_spacing();

    // ── X Axis
    if (widgets::section_header("X AXIS", &sec_axis_x_, font_heading_))
    {
        if (widgets::begin_animated_section("X AXIS"))
        {
            widgets::begin_group("xaxis");
            auto xlim = ax.x_limits();
            // Doubles: epoch-second and other large ranges keep their digits.
            double xmin_d        = xlim.min;
            double xmax_d        = xlim.max;
            bool   xrange_active = false;
            ImGui::PushID(&ax);   // a number half typed for another plot is not for this one
            const bool xrange_edited =
                widgets::range_field("Range", xmin_d, xmax_d, &xrange_active);
            ImGui::PopID();
            if (xrange_edited)
            {
                const AxisLimits old_x = ax.x_limits();
                const AxisLimits old_y = ax.y_limits();
                if (figure_vm_)
                    figure_vm_->get_or_create_axes_vm(&ax).set_visual_xlim(xmin_d, xmax_d);
                else
                    ax.xlim(xmin_d, xmax_d);
                if (!xlim_edit_active_)
                    ++limits_edit_serial_;
                xlim_edit_active_ = true;
                if (on_limits_edited_)
                    on_limits_edited_(ax,
                                      old_x,
                                      old_y,
                                      "inspector-xlim:" + std::to_string(limits_edit_serial_));
            }
            if (!xrange_active)
                xlim_edit_active_ = false;
            draw_scale_field(ax, true);
            {
                bool dt = ax.xaxis_datetime();
                if (widgets::checkbox_field("Datetime Ticks", dt))
                    ax.xaxis_datetime(dt);
            }
            std::string xlabel = ax.get_xlabel();
            if (widgets::text_field("Label", xlabel, "Add an axis label"))
            {
                ax.xlabel(xlabel);
            }
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Y Axis
    if (widgets::section_header("Y AXIS", &sec_axis_y_, font_heading_))
    {
        if (widgets::begin_animated_section("Y AXIS"))
        {
            widgets::begin_group("yaxis");
            auto ylim = ax.y_limits();
            // Doubles: epoch-second and other large ranges keep their digits.
            double ymin_d        = ylim.min;
            double ymax_d        = ylim.max;
            bool   yrange_active = false;
            ImGui::PushID(&ax);   // a number half typed for another plot is not for this one
            const bool yrange_edited =
                widgets::range_field("Range", ymin_d, ymax_d, &yrange_active);
            ImGui::PopID();
            if (yrange_edited)
            {
                const AxisLimits old_x = ax.x_limits();
                const AxisLimits old_y = ax.y_limits();
                if (figure_vm_)
                    figure_vm_->get_or_create_axes_vm(&ax).set_visual_ylim(ymin_d, ymax_d);
                else
                    ax.ylim(ymin_d, ymax_d);
                if (!ylim_edit_active_)
                    ++limits_edit_serial_;
                ylim_edit_active_ = true;
                if (on_limits_edited_)
                    on_limits_edited_(ax,
                                      old_x,
                                      old_y,
                                      "inspector-ylim:" + std::to_string(limits_edit_serial_));
            }
            if (!yrange_active)
                ylim_edit_active_ = false;
            draw_scale_field(ax, false);
            {
                bool dt = ax.yaxis_datetime();
                if (widgets::checkbox_field("Datetime Ticks", dt))
                    ax.yaxis_datetime(dt);
            }
            std::string ylabel = ax.get_ylabel();
            if (widgets::text_field("Label", ylabel, "Add an axis label"))
            {
                ax.ylabel(ylabel);
            }
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    if (ax.twin())
        draw_right_y_axis_section(ax);

    // ── Grid & Border
    if (widgets::section_header("GRID & BORDER", &sec_grid_, font_heading_))
    {
        if (widgets::begin_animated_section("GRID & BORDER"))
        {
            widgets::begin_group("grid");
            bool grid = ax.grid_enabled();
            if (widgets::checkbox_field("Show Grid", grid))
            {
                ax.set_grid_enabled(grid);
            }
            bool border = ax.border_enabled();
            if (widgets::checkbox_field("Show Border", border))
            {
                ax.set_border_enabled(border);
            }

            bool minor_grid = ax.minor_grid_enabled();
            if (widgets::checkbox_field("Minor Grid", minor_grid))
                ax.minor_grid(minor_grid);
            bool minor_ticks = ax.minor_ticks_enabled();
            if (widgets::checkbox_field("Minor Ticks", minor_ticks))
                ax.minor_ticks(minor_ticks);
            bool despine = ax.despined();
            if (widgets::checkbox_field("Hide Top/Right Spines", despine))
                ax.despine(despine);
            {
                const char* dirs[] = {"Out", "In"};
                int         dir    = ax.tick_direction() == TickDirection::In ? 1 : 0;
                if (widgets::combo_field("Ticks", dir, dirs, 2))
                    ax.tick_direction(dir == 1 ? TickDirection::In : TickDirection::Out);
            }

            draw_axis_style_fields(ax);
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Autoscale
    if (widgets::section_header("AUTOSCALE", &sec_style_, font_heading_))
    {
        if (widgets::begin_animated_section("AUTOSCALE"))
        {
            widgets::begin_group("autoscale");
            const char* modes[] = {"Fit", "Tight", "Padded", "Manual"};
            int         mode    = static_cast<int>(ax.get_autoscale_mode());
            if (widgets::combo_field("Mode", mode, modes, 4))
            {
                ax.autoscale_mode(static_cast<AutoscaleMode>(mode));
            }
            if (widgets::button_field("Auto-fit Now"))
            {
                fit_view(ax);
            }
            widgets::end_group();
            widgets::end_animated_section();
        }
    }

    // ── Bars: how several bar series share a position
    const bool has_bars = std::any_of(
        ax.series().begin(),
        ax.series().end(),
        [](const auto& s) { return dynamic_cast<const BarSeries*>(s.get()) != nullptr; });
    if (has_bars && widgets::section_header("BARS", &sec_bars_, font_heading_))
    {
        if (widgets::begin_animated_section("BARS"))
        {
            widgets::begin_group("bars");
            const char* modes[] = {"Grouped", "Stacked", "Overlay"};
            int         mode    = static_cast<int>(ax.bar_mode());
            if (widgets::combo_field("Mode", mode, modes, 3))
            {
                ax.bar_mode(static_cast<BarMode>(mode));
            }
            widgets::end_group();
            widgets::end_animated_section();
        }
    }

    // ── Axes Statistics (aggregate across all series)
    if (widgets::section_header("STATISTICS", &sec_axes_stats_, font_heading_))
    {
        if (widgets::begin_animated_section("STATISTICS"))
        {
            widgets::begin_group("axes_stats");
            draw_axes_statistics(ax);
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Reference Lines (hidden from legend, manageable here)
    if (widgets::section_header("REFERENCE LINES", &sec_ref_lines_, font_heading_))
    {
        if (widgets::begin_animated_section("REFERENCE LINES"))
        {
            widgets::begin_group("ref_lines");
            draw_reference_lines(ax);
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    track_axes_edit(ax, props_before);
}

// ─── Axis style fields ──────────────────────────────────────────────────────

void Inspector::draw_axis_style_fields(AxesBase& ax)
{
    auto&           as     = ax.axis_style();
    const AxisStyle before = as;
    bool            edited = false;

    edited |= widgets::color_field("Grid Color", as.grid_color);
    edited |= widgets::drag_field("Grid Width", as.grid_width, 0.1f, 0.5f, 5.0f, "%.1f px");
    edited |= widgets::drag_field("Tick Length", as.tick_length, 0.5f, 0.0f, 20.0f, "%.0f px");

    // Font sizes: 0 in the AxisStyle means "theme size"; show and edit the
    // effective size so dragging starts from what is drawn.
    auto size_field = [&](const char* label, float& value, float theme_px)
    {
        float shown = resolve_axis_font_px(value, theme_px);
        if (!widgets::drag_field(label, shown, 0.25f, 6.0f, 48.0f, "%.0f px"))
            return false;
        value = shown;
        return true;
    };
    edited |= size_field("Tick Size", as.tick_size, THEME_TICK_FONT_PX);
    edited |= size_field("Label Size", as.label_size, THEME_LABEL_FONT_PX);
    edited |= size_field("Title Size", as.title_size, THEME_TITLE_FONT_PX);

    // Colours: alpha 0 means "theme colour"; the swatch shows the theme
    // colour until one is picked.
    auto color_field =
        [&](const char* label, spectra::Color& value, const spectra::Color& theme_col)
    {
        spectra::Color shown = axis_color_is_set(value) ? value : theme_col;
        if (!widgets::color_field(label, shown))
            return false;
        if (!(shown.a > 0.0f))
            shown.a = 1.0f / 255.0f;   // keep a picked colour distinct from "theme"
        value = shown;
        return true;
    };
    const auto& tc = theme();
    edited |= color_field("Tick Label Color",
                          as.tick_color,
                          spectra::Color{tc.tick_label.r, tc.tick_label.g, tc.tick_label.b, 1.0f});
    edited |= color_field(
        "Label Color",
        as.label_color,
        spectra::Color{tc.text_secondary.r, tc.text_secondary.g, tc.text_secondary.b, 1.0f});
    const bool custom_text = axis_color_is_set(as.tick_color) || axis_color_is_set(as.label_color)
                             || as.tick_size > 0.0f || as.label_size != AxisStyle{}.label_size
                             || as.title_size != AxisStyle{}.title_size;
    if (custom_text && widgets::button_field("Reset Text Style"))
    {
        const AxisStyle defaults;
        as.tick_color  = defaults.tick_color;
        as.label_color = defaults.label_color;
        as.tick_size   = defaults.tick_size;
        as.label_size  = defaults.label_size;
        as.title_size  = defaults.title_size;
        edited         = true;
    }

    // One undo step per interaction: remember the style before the first
    // change and push once the drag / picker is released.
    if (edited && (!axis_style_edit_.open || axis_style_edit_.axes != &ax))
        axis_style_edit_ = {&ax, before, true};
    if (axis_style_edit_.open && axis_style_edit_.axes == &ax && !ImGui::IsAnyItemActive())
    {
        if (drawn_figure_)
            undoable_axis_style(undo_mgr_, *drawn_figure_, ax, axis_style_edit_.before, as);
        axis_style_edit_ = {};
    }
}

// ─── Axes Picker ────────────────────────────────────────────────────────────

void Inspector::draw_axes_picker(Figure& fig)
{
    const auto slots = figure_axes_slots(fig);
    if (slots.size() < 2)
        return;

    std::vector<std::string> names;
    std::vector<const char*> items;
    names.reserve(slots.size());
    int current = 0;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        names.push_back(
            std::format("Axes {}{}", slots[i].index + 1, slots[i].axes3d ? " (3D)" : ""));
        if (slots[i].base == ctx_.axes_base || (ctx_.axes && slots[i].axes2d == ctx_.axes))
            current = static_cast<int>(i);
    }
    for (const auto& n : names)
        items.push_back(n.c_str());

    widgets::begin_group("axes_picker");
    if (widgets::combo_field("Axes", current, items.data(), static_cast<int>(items.size())))
    {
        select_axes_slot(ctx_, fig, slots[static_cast<size_t>(current)]);
    }
    widgets::end_group();
    widgets::section_spacing();
}

// ─── 3D Axes Properties ─────────────────────────────────────────────────────

void Inspector::draw_axes3d_properties(Axes3D& ax, int index)
{
    const auto& c = theme();

    // Context title
    if (font_title_)
        ImGui::PushFont(font_title_);
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));
    const std::string title = std::format("Axes {} (3D)", index + 1);
    ImGui::TextUnformatted(title.c_str());
    ImGui::PopStyleColor();
    if (font_title_)
        ImGui::PopFont();

    widgets::small_spacing();

    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    const std::string sub = std::format("{} series", ax.series().size());
    ImGui::TextUnformatted(sub.c_str());
    ImGui::PopStyleColor();

    widgets::section_spacing();
    widgets::begin_group("axes3d_title");
    std::string ax_title = ax.get_title();
    if (widgets::text_field("Title", ax_title, "Add a title"))
    {
        doc_write("Change 3D title", [&] { ax.title(ax_title); });
    }
    widgets::end_group();

    widgets::section_spacing();
    widgets::separator();
    widgets::section_spacing();

    // ── X / Y / Z axis: range + label
    struct AxisRow
    {
        const char* header;
        const char* group;
        bool*       open;
        AxisLimits (Axes3D::*limits)() const;
        void (Axes3D::*set_limits)(double, double);
        const std::string& (Axes3D::*label)() const;
        void (Axes3D::*set_label)(const std::string&);
    };
    const AxisRow rows[] = {
        {"X AXIS",
         "axes3d_x",
         &sec_axis_x_,
         &Axes3D::x_limits,
         &Axes3D::xlim,
         &Axes3D::get_xlabel,
         &Axes3D::xlabel},
        {"Y AXIS",
         "axes3d_y",
         &sec_axis_y_,
         &Axes3D::y_limits,
         &Axes3D::ylim,
         &Axes3D::get_ylabel,
         &Axes3D::ylabel},
        {"Z AXIS",
         "axes3d_z",
         &sec_axis_z_,
         &Axes3D::z_limits,
         &Axes3D::zlim,
         &Axes3D::get_zlabel,
         &Axes3D::zlabel},
    };
    for (const auto& row : rows)
    {
        if (!widgets::section_header(row.header, row.open, font_heading_))
            continue;
        if (!widgets::begin_animated_section(row.group))
            continue;
        widgets::begin_group(row.group);
        const AxisLimits lim  = (ax.*row.limits)();
        double           lo_d = lim.min;
        double           hi_d = lim.max;
        if (widgets::drag_field2("Range", lo_d, hi_d, 0.0f, "%.8g") && lo_d < hi_d)
        {
            doc_write("Change 3D axes", [&] { (ax.*row.set_limits)(lo_d, hi_d); });
        }
        std::string label = (ax.*row.label)();
        if (widgets::text_field("Label", label, "Add an axis label"))
        {
            doc_write("Change 3D axes", [&] { (ax.*row.set_label)(label); });
        }
        widgets::end_group();
        widgets::small_spacing();
        widgets::end_animated_section();
    }

    // ── Grid & Box
    if (widgets::section_header("GRID & BOX", &sec_grid_, font_heading_))
    {
        if (widgets::begin_animated_section("GRID & BOX"))
        {
            widgets::begin_group("axes3d_grid");
            bool grid = ax.grid_enabled();
            if (widgets::checkbox_field("Show Grid", grid))
            {
                doc_write("Change 3D grid", [&] { ax.grid(grid); });
            }
            const int planes       = static_cast<int>(ax.grid_planes());
            auto      plane_toggle = [&](const char* label, Axes3D::GridPlane p)
            {
                const int bit = static_cast<int>(p);
                bool      on  = (planes & bit) != 0;
                if (widgets::checkbox_field(label, on))
                {
                    const int cur = static_cast<int>(ax.grid_planes());
                    doc_write("Change 3D grid",
                              [&] { ax.set_grid_planes(on ? (cur | bit) : (cur & ~bit)); });
                }
            };
            plane_toggle("XY Plane", Axes3D::GridPlane::XY);
            plane_toggle("XZ Plane", Axes3D::GridPlane::XZ);
            plane_toggle("YZ Plane", Axes3D::GridPlane::YZ);
            // Box style: back panes (default), all 12 edges, or none.
            const char* box_styles[] = {"Back panes", "Full box", "None"};
            int         box_style    = static_cast<int>(ax.box_style());
            if (widgets::combo_field("Box", box_style, box_styles, 3))
            {
                doc_write("Change 3D grid",
                          [&] { ax.box_style(static_cast<BoxStyle>(box_style)); });
            }
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Lighting
    if (widgets::section_header("LIGHTING", &sec_lighting_, font_heading_))
    {
        if (widgets::begin_animated_section("LIGHTING"))
        {
            widgets::begin_group("axes3d_lighting");
            bool lit = ax.lighting_enabled();
            if (widgets::checkbox_field("Enable Lighting", lit))
            {
                doc_write("Change 3D lighting", [&] { ax.lighting_enabled(lit); });
            }
            if (lit)
            {
                // Fixed: a direction tied to the data axes; Headlight: from the camera.
                const char* light_modes[] = {"Fixed", "Headlight"};
                int         mode          = static_cast<int>(ax.light_mode());
                if (widgets::combo_field("Light", mode, light_modes, 2))
                    doc_write("Change 3D lighting",
                              [&] { ax.light_mode(static_cast<LightMode>(mode)); });
                if (ax.light_mode() == LightMode::Fixed)
                {
                    float az      = ax.light_azimuth();
                    float el      = ax.light_elevation();
                    bool  changed = false;
                    changed |= widgets::slider_field("Azimuth", az, -180.0f, 180.0f, "%.0f deg");
                    changed |= widgets::slider_field("Elevation", el, -90.0f, 90.0f, "%.0f deg");
                    if (changed)
                        doc_write("Change 3D lighting", [&] { ax.light_angles(az, el); });
                }
            }
            // Depth cue for every series (scatter points also have their own).
            float fog = ax.fog();
            if (widgets::slider_field("Fog", fog, 0.0f, 1.0f, fog > 0.0f ? "%.2f" : "off"))
                doc_write("Change 3D lighting", [&] { ax.fog(fog); });
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Camera
    if (widgets::section_header("CAMERA", &sec_camera_, font_heading_))
    {
        if (widgets::begin_animated_section("CAMERA"))
        {
            widgets::begin_group("axes3d_camera");
            Camera&     cam     = ax.camera();
            const char* modes[] = {"Perspective", "Orthographic"};
            int         mode    = static_cast<int>(cam.projection_mode);
            if (widgets::combo_field("Projection", mode, modes, 2))
            {
                const auto new_mode = static_cast<Camera::ProjectionMode>(mode);
                if (cam.projection_mode != new_mode)
                {
                    if (input_handler_)
                    {
                        input_handler_->toggle_axes3d_projection(&ax);
                    }
                    else
                    {
                        edit_drawn(new_mode == Camera::ProjectionMode::Orthographic
                                       ? "Orthographic projection"
                                       : "Perspective projection",
                                   [&]
                                   {
                                       if (new_mode == Camera::ProjectionMode::Orthographic)
                                           cam.set_ortho_size(cam.perspective_matched_ortho_size());
                                       cam.set_projection(new_mode);
                                   });
                    }
                }
            }
            bool equal = ax.equal_aspect();
            if (widgets::checkbox_field("Equal Aspect", equal))
                edit_drawn(equal ? "Equal 3D aspect" : "Free 3D aspect",
                           [&] { ax.equal_aspect(equal); });
            float az = cam.azimuth;
            if (widgets::drag_field("Azimuth", az, 0.5f, -360.0f, 360.0f, "%.1f deg"))
            {
                doc_write("Change 3D camera", [&] { cam.set_azimuth(az); });
            }
            float el = cam.elevation;
            if (widgets::drag_field("Elevation", el, 0.5f, -89.0f, 89.0f, "%.1f deg"))
            {
                doc_write("Change 3D camera", [&] { cam.set_elevation(el); });
            }
            if (cam.projection_mode == Camera::ProjectionMode::Perspective)
            {
                float fov = cam.fov;
                if (widgets::drag_field("Field of View", fov, 0.5f, 5.0f, 120.0f, "%.0f deg"))
                {
                    doc_write("Change 3D camera", [&] { cam.set_fov(fov); });
                }
            }
            if (widgets::button_field("Reset Camera"))
                edit_drawn("Reset 3D camera", [&] { ax.reset_camera(); });
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Autoscale
    if (widgets::section_header("AUTOSCALE", &sec_style_, font_heading_))
    {
        if (widgets::begin_animated_section("AUTOSCALE"))
        {
            widgets::begin_group("axes3d_autoscale");
            if (widgets::button_field("Auto-fit Now"))
                edit_drawn("Auto-fit 3D", [&] { ax.auto_fit(); });
            widgets::end_group();
            widgets::end_animated_section();
        }
    }
}

// ─── Reference Lines ─────────────────────────────────────────────────────────

Series& Inspector::add_reference_line(Axes& ax, bool horizontal, double value)
{
    Series*    made = nullptr;
    const auto add  = [&](StructureChange&)
    {
        made = horizontal ? &add_horizontal_reference_line(ax, value)
                          : &add_vertical_reference_line(ax, value);
    };
    // One undo step by node ID: undo takes the line out, redo makes it again.
    if (undo_mgr_ && drawn_figure_)
        edit_structure(undo_mgr_,
                       *drawn_figure_,
                       horizontal ? "Add horizontal reference line" : "Add vertical reference line",
                       add);
    else
    {
        StructureChange none;
        add(none);
    }
    return *made;
}

void Inspector::draw_reference_lines(Axes& ax)
{
    const auto& c = theme();

    // Add row: a value and one button per direction (QA S4-14; the Plot
    // menu only adds lines at 0).
    {
        ImGui::PushID("ref_add");
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(c.text_secondary));
        ImGui::TextUnformatted("At");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputDouble("##value", &ref_line_value_, 0.0, 0.0, "%.6g");
        if (!std::isfinite(ref_line_value_))
            ref_line_value_ = 0.0;
        const float gap    = ImGui::GetStyle().ItemSpacing.x;
        const float half_w = std::max(1.0f, (ImGui::GetContentRegionAvail().x - gap) * 0.5f);
        if (ImGui::Button("+ Horizontal", ImVec2(half_w, 0.0f)))
            add_reference_line(ax, true, ref_line_value_);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Add a horizontal line at y = %g", ref_line_value_);
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button("+ Vertical", ImVec2(half_w, 0.0f)))
            add_reference_line(ax, false, ref_line_value_);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Add a vertical line at x = %g", ref_line_value_);
        ImGui::PopID();
        widgets::small_spacing();
    }

    // Collect reference lines (Axes::hline / Axes::vline only).
    struct RefEntry
    {
        size_t         index;
        std::string    label;
        spectra::Color color;
    };
    std::vector<RefEntry> refs;

    auto& series_list = ax.series_mut();
    for (size_t i = 0; i < series_list.size(); ++i)
    {
        if (series_list[i] && series_list[i]->is_reference_line())
        {
            RefEntry e;
            e.index = i;
            e.label = series_list[i]->label();
            e.color = series_list[i]->color();
            refs.push_back(std::move(e));
        }
    }

    if (refs.empty())
    {
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImVec4(c.text_tertiary.r, c.text_tertiary.g, c.text_tertiary.b, c.text_tertiary.a));
        ImGui::TextUnformatted("No reference lines");
        ImGui::PopStyleColor();
        return;
    }

    const float scale = overlay_scale();
    ImFont*     icf   = icon_font(tokens::ICON_SM);
    ImFont*     fnt   = icf ? icf : ImGui::GetFont();
    float       gsz   = tokens::ICON_SM * scale;

    // Deferred removals (avoid mutating during iteration)
    std::vector<size_t> to_remove;

    for (size_t ri = 0; ri < refs.size(); ++ri)
    {
        ImGui::PushID(static_cast<int>(ri));

        auto&  ref     = refs[ri];
        float  row_h   = tokens::SERIES_ROW_HEIGHT * scale;
        ImVec2 row_min = ImGui::GetCursorScreenPos();
        float  avail_w = ImGui::GetContentRegionAvail().x;
        ImVec2 row_max = ImVec2(row_min.x + avail_w, row_min.y + row_h);
        float  cy      = row_min.y + row_h * 0.5f;

        // Hover background
        bool hovered = ImGui::IsMouseHoveringRect(row_min, row_max);
        if (hovered)
        {
            ImGui::GetWindowDrawList()->AddRectFilled(
                row_min,
                row_max,
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(c.bg_tertiary.r, c.bg_tertiary.g, c.bg_tertiary.b, 0.4f)),
                tokens::RADIUS_MD * scale);
        }

        // Color dot
        const float dot_sz  = 10.0f * scale;
        const float pad_l   = 8.0f * scale;
        float       x_dot   = row_min.x + pad_l;
        ImU32       dot_col = ImGui::ColorConvertFloat4ToU32(
            ImVec4(ref.color.r, ref.color.g, ref.color.b, ref.color.a));
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x_dot, cy - dot_sz * 0.5f),
                                                  ImVec2(x_dot + dot_sz, cy + dot_sz * 0.5f),
                                                  dot_col,
                                                  tokens::RADIUS_SM * scale);

        // Label
        float label_x = x_dot + dot_sz + 8.0f * scale;
        ImGui::SetCursorScreenPos(ImVec2(label_x, cy - ImGui::GetTextLineHeight() * 0.5f));
        ImGui::TextUnformatted(ref.label.c_str());

        // Delete button (trash icon)
        const float btn_sz = 22.0f * scale;
        float       btn_x  = row_max.x - btn_sz - 8.0f * scale;
        float       btn_y  = cy - btn_sz * 0.5f;

        ImGui::SetCursorScreenPos(ImVec2(btn_x, btn_y));
        std::string del_id = std::format("##refdel_{}", ri);
        if (ImGui::InvisibleButton(del_id.c_str(), ImVec2(btn_sz, btn_sz)))
            to_remove.push_back(ref.index);

        if (ImGui::IsItemHovered())
        {
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(btn_x, btn_y),
                                                      ImVec2(btn_x + btn_sz, btn_y + btn_sz),
                                                      to_imu32(theme().error, 0.2f),
                                                      tokens::RADIUS_SM * scale);
            ImGui::SetTooltip("Remove reference line");
        }

        ImVec4 icon_col = to_imvec4(theme().error, 0.75f);
        ImVec2 tsz      = fnt->CalcTextSizeA(gsz, FLT_MAX, 0.0f, icon_str(Icon::Trash));
        ImGui::GetWindowDrawList()->AddText(
            fnt,
            gsz,
            ImVec2(btn_x + (btn_sz - tsz.x) * 0.5f, btn_y + (btn_sz - gsz) * 0.5f + 1.0f),
            ImGui::ColorConvertFloat4ToU32(icon_col),
            icon_str(Icon::Trash));

        // Advance cursor
        ImGui::SetCursorScreenPos(ImVec2(row_min.x, row_max.y));
        ImGui::Dummy(ImVec2(0, 0));

        ImGui::PopID();
    }

    // Apply deferred removals (reverse order to keep indices valid), each as
    // one undo step by node ID: undo puts the line back with its samples.
    for (auto it = to_remove.rbegin(); it != to_remove.rend(); ++it)
    {
        const size_t at          = *it;
        const auto   remove_line = [&](StructureChange&)
        {
            const auto& list = ax.series();
            if (at < list.size() && list[at])
                keep_samples(*list[at]);   // the undo's Create holds them
            ax.remove_series(at);
        };
        if (undo_mgr_ && drawn_figure_)
            edit_structure(undo_mgr_, *drawn_figure_, "Remove reference line", remove_line);
        else
        {
            StructureChange none;
            remove_line(none);
        }
    }
}

// ─── Series Properties ──────────────────────────────────────────────────────

// Colormap picker (None + every built-in map, "custom" while a user lookup
// table is set) and a Reversed toggle, for any series with the colormap API.
// The writes go through @p doc_write (Inspector::doc_write): a colormap is not
// part of SeriesStyleState, so track_series_edit() does not cover it.
using DocWriteFn = std::function<void(const char* label, const std::function<void()>& write)>;

template <typename S>
static void draw_colormap_controls(S& series, const DocWriteFn& doc_write)
{
    const Colormap&           cm = series.cmap();
    std::vector<const char*>  names{"none"};
    std::vector<ColormapType> types{ColormapType::None};
    for (ColormapType t : builtin_colormaps())
    {
        names.push_back(colormap_name(t).data());
        types.push_back(t);
    }
    if (cm.is_custom())
    {
        names.push_back("custom");
        types.push_back(ColormapType::Custom);
    }
    const auto it  = std::find(types.begin(), types.end(), cm.type());
    int        idx = it == types.end() ? 0 : static_cast<int>(it - types.begin());
    if (widgets::combo_field("Colormap", idx, names.data(), static_cast<int>(names.size()))
        && types[static_cast<size_t>(idx)] != cm.type()
        && types[static_cast<size_t>(idx)] != ColormapType::Custom)
        doc_write("Change colormap", [&] { series.colormap(types[static_cast<size_t>(idx)]); });
    bool reversed = cm.is_reversed();
    if (!cm.is_none() && widgets::toggle_field("Reversed", reversed))
        doc_write("Change colormap", [&] { series.colormap_reversed(reversed); });
}

// Phong material of a surface / mesh: 0 keeps the shader default.
template <typename S>
static void draw_material_controls(S& series, const DocWriteFn& doc_write)
{
    float amb = series.ambient();
    if (widgets::slider_field("Ambient", amb, 0.0f, 1.0f, amb > 0.0f ? "%.2f" : "auto"))
        doc_write("Change material", [&] { series.ambient(amb); });
    float spec = series.specular();
    if (widgets::slider_field("Specular", spec, 0.0f, 1.0f, spec > 0.0f ? "%.2f" : "auto"))
        doc_write("Change material", [&] { series.specular(spec); });
    float shin = series.shininess();
    if (widgets::slider_field("Shininess", shin, 0.0f, 128.0f, shin > 0.0f ? "%.0f" : "auto"))
        doc_write("Change material", [&] { series.shininess(shin); });
    bool two_sided = series.double_sided();
    if (widgets::toggle_field("Double-sided", two_sided))
        doc_write("Change material", [&] { series.double_sided(two_sided); });
}

// Surface: colormap, colormap alpha, edges, wireframe, floor contours, material.
static void draw_surface_controls(SurfaceSeries& surface, const DocWriteFn& doc_write)
{
    draw_colormap_controls(surface, doc_write);
    bool cmap_alpha = surface.colormap_alpha();
    if (widgets::toggle_field("Colormap Alpha", cmap_alpha))
        doc_write("Change surface", [&] { surface.colormap_alpha(cmap_alpha); });
    bool wire = surface.wireframe();
    if (widgets::toggle_field("Wireframe", wire))
        doc_write("Change surface", [&] { surface.wireframe(wire); });
    if (!wire)
    {
        bool edges = surface.show_edges();
        if (widgets::toggle_field("Edges", edges))
            doc_write("Change surface", [&] { surface.show_edges(edges); });
        if (edges)
        {
            spectra::Color ec = surface.edge_color();
            if (widgets::color_field("Edge Color", ec))
                doc_write("Change surface", [&] { surface.edge_color(ec); });
        }
    }
    bool contours = surface.contour_projection();
    if (widgets::toggle_field("Floor Contours", contours))
        doc_write("Change surface", [&] { surface.contour_projection(contours); });
    if (contours)
    {
        auto levels = static_cast<float>(surface.contour_levels());
        if (widgets::slider_field("Contour Levels", levels, 2.0f, 40.0f, "%.0f"))
            doc_write("Change surface",
                      [&] { surface.contour_levels(static_cast<int>(std::lround(levels))); });
    }
    draw_material_controls(surface, doc_write);
}

// Mesh: wireframe and material.
static void draw_mesh_controls(MeshSeries& mesh, const DocWriteFn& doc_write)
{
    bool wire = mesh.wireframe();
    if (widgets::toggle_field("Wireframe", wire))
        doc_write("Change mesh", [&] { mesh.wireframe(wire); });
    draw_material_controls(mesh, doc_write);
}

void Inspector::draw_series_properties(Series& s, int /*index*/)
{
    const auto& c = theme();

    // Context header with color swatch
    if (font_title_)
        ImGui::PushFont(font_title_);
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_primary.r, c.text_primary.g, c.text_primary.b, c.text_primary.a));

    // Determine concrete series type name and capabilities
    auto* const line2d    = dynamic_cast<LineSeries*>(&s);
    auto* const scatter2d = dynamic_cast<ScatterSeries*>(&s);
    auto* const bar_s     = dynamic_cast<BarSeries*>(&s);
    auto* const hist_s    = dynamic_cast<HistogramSeries*>(&s);
    auto* const box_s     = dynamic_cast<BoxPlotSeries*>(&s);
    auto* const violin_s  = dynamic_cast<ViolinSeries*>(&s);
    auto* const band_s    = dynamic_cast<BandSeries*>(&s);
    auto* const stem_s    = dynamic_cast<StemSeries*>(&s);
    auto* const image_s   = dynamic_cast<ImageSeries*>(&s);
    auto* const contour_s = dynamic_cast<ContourSeries*>(&s);
    auto* const line3d    = dynamic_cast<LineSeries3D*>(&s);
    auto* const scatter3d = dynamic_cast<ScatterSeries3D*>(&s);
    auto* const surface   = dynamic_cast<SurfaceSeries*>(&s);
    auto* const mesh      = dynamic_cast<MeshSeries*>(&s);
    const char* type_name = "Series";
    if (line2d)
        type_name = "Line Series";
    else if (scatter2d)
        type_name = "Scatter Series";
    else if (bar_s)
        type_name = "Bar Series";
    else if (hist_s)
        type_name = "Histogram";
    else if (box_s)
        type_name = "Box Plot";
    else if (violin_s)
        type_name = "Violin Plot";
    else if (band_s)
        type_name = "Band / Fill";
    else if (stem_s)
        type_name = "Stem Plot";
    else if (image_s)
        type_name = "Image / Heatmap";
    else if (contour_s)
        type_name = "Contour";
    else if (line3d)
        type_name = "3D Line";
    else if (scatter3d)
        type_name = "3D Scatter";
    else if (surface)
        type_name = "Surface";
    else if (mesh)
        type_name = "Mesh";
    const bool has_line_style = (line2d || band_s || stem_s || contour_s);
    const bool has_markers    = (line2d || scatter2d || scatter3d);

    // The series' name; its type is on the swatch row below, so the header
    // does not say it twice (QA S4-30).
    const char* name = s.label().empty() ? "Unnamed" : s.label().c_str();
    ImGui::TextUnformatted(name);
    ImGui::PopStyleColor();
    if (font_title_)
        ImGui::PopFont();

    widgets::small_spacing();

    // Color swatch + type badge
    {
        const auto&    sc = s.color();
        spectra::Color swatch_col{sc.r, sc.g, sc.b, sc.a};
        widgets::color_swatch(swatch_col, 16.0f * overlay_scale());
    }
    ImGui::SameLine(0.0f, tokens::SPACE_2 * overlay_scale());
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(c.text_secondary.r, c.text_secondary.g, c.text_secondary.b, c.text_secondary.a));
    ImGui::TextUnformatted(type_name);
    ImGui::PopStyleColor();

    widgets::section_spacing();
    widgets::separator();
    widgets::section_spacing();

    const SeriesStyleState style_before = capture_series_style(s);
    // The type-specific helpers below are free functions: they record their
    // writes through the Inspector's document gesture.
    const DocWriteFn doc_write_fn = [this](const char* label, const std::function<void()>& write)
    { doc_write(label, write); };

    // ── Appearance
    if (widgets::section_header("APPEARANCE", &sec_appearance_, font_heading_))
    {
        if (widgets::begin_animated_section("APPEARANCE"))
        {
            widgets::begin_group("appearance");

            draw_series_type_field(s);

            // The name first: renaming is the most common edit (QA S2-29).
            std::string lbl = s.label();
            if (widgets::text_field("Label", lbl, "Add a label"))
            {
                if (figure_vm_)
                    figure_vm_->get_or_create_series_vm(&s).set_label(lbl);
                else
                    s.label(lbl);
            }
            draw_series_y_axis_field(s);

            // Coloured by value: the series' own colour is drawn nowhere.  (A
            // contour takes a picked colour in place of its colormap.)
            const bool by_value = image_s || (scatter2d && scatter2d->has_colormap())
                                  || (scatter3d && scatter3d->has_colormap())
                                  || (surface && !surface->cmap().is_none());
            spectra::Color col = s.color();
            ImGui::BeginGroup();
            ImGui::BeginDisabled(by_value);
            if (widgets::color_field("Color", col))
            {
                if (figure_vm_)
                    figure_vm_->get_or_create_series_vm(&s).set_color(col);
                else
                    s.set_color(col);
            }
            ImGui::EndDisabled();
            ImGui::EndGroup();
            if (by_value && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s",
                                  image_s && image_s->is_rgba()
                                      ? "The image has its own colors"
                                      : "The colors come from the colormap");

            bool vis = s.visible();
            if (widgets::toggle_field("Visible", vis))
            {
                if (figure_vm_)
                    figure_vm_->get_or_create_series_vm(&s).set_visible(vis);
                else
                    s.visible(vis);
            }

            // Line style dropdown (only for series that actually draw lines)
            if (has_line_style)
            {
                static const char* line_style_names[] =
                    {"None", "Solid", "Dashed", "Dotted", "Dash-Dot", "Dash-Dot-Dot"};
                int ls_idx = static_cast<int>(s.line_style());
                // Each style drawn as a short line before its name (QA S4-31).
                auto line_sample =
                    [](ImDrawList* dl, const ImVec2& lo, const ImVec2& hi, int i, ImU32 col)
                {
                    if (i > 0)
                        draw_line_sample(dl,
                                         lo.x,
                                         hi.x,
                                         (lo.y + hi.y) * 0.5f,
                                         static_cast<spectra::LineStyle>(i),
                                         1.5f,
                                         col);
                };
                if (widgets::combo_field_with_samples("Line Style",
                                                      ls_idx,
                                                      line_style_names,
                                                      6,
                                                      line_sample))
                {
                    s.line_style(static_cast<spectra::LineStyle>(ls_idx));
                }
            }
            if (bar_s)
            {
                // A share of the distance between two bars: positions can be 0.01
                // or 86400 apart.
                if (bar_spacing_.series_id != s.instance_id()
                    || bar_spacing_.generation != s.change_generation())
                    bar_spacing_ = {s.instance_id(),
                                    s.change_generation(),
                                    bar_width_for(bar_s->bar_positions()) / BAR_FILL_FRACTION};
                float share = bar_s->bar_width() / bar_spacing_.spacing * 100.0f;
                if (widgets::slider_field("Bar Width", share, 5.0f, 100.0f, "%.0f %%"))
                    bar_s->bar_width(share * 0.01f * bar_spacing_.spacing);
            }
            else if (hist_s)
            {
                draw_histogram_bins_field(*hist_s);
            }
            else if (image_s)
            {
                widgets::info_row("Grid",
                                  std::format("{} x {}", image_s->rows(), image_s->cols()).c_str());
            }
            else if (contour_s)
            {
                widgets::info_row("Levels",
                                  std::format("{}", contour_s->level_values().size()).c_str());
            }

            // Marker style dropdown (series that draw markers)
            if (has_markers)
            {
                static const char* marker_style_names[] = {"None",
                                                           "Point",
                                                           "Circle",
                                                           "Plus",
                                                           "Cross",
                                                           "Star",
                                                           "Square",
                                                           "Diamond",
                                                           "Triangle Up",
                                                           "Triangle Down",
                                                           "Triangle Left",
                                                           "Triangle Right",
                                                           "Pentagon",
                                                           "Hexagon",
                                                           "Filled Circle",
                                                           "Filled Square",
                                                           "Filled Diamond",
                                                           "Filled Triangle Up"};
                // A scatter without a marker style draws a filled dot
                // (draw/scatter_marker.hpp): show that, not "None".
                const char* names[18];
                std::copy(std::begin(marker_style_names), std::end(marker_style_names), names);
                if (scatter2d || scatter3d)
                    names[0] = "Dot (default)";
                int  ms_idx = static_cast<int>(s.marker_style());
                auto marker_sample =
                    [](ImDrawList* dl, const ImVec2& lo, const ImVec2& hi, int i, ImU32 col)
                {
                    if (i > 0)
                        draw_marker_sample(dl,
                                           ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f),
                                           (hi.y - lo.y) * 0.32f,
                                           static_cast<spectra::MarkerStyle>(i),
                                           col);
                };
                if (widgets::combo_field_with_samples("Marker", ms_idx, names, 18, marker_sample))
                {
                    s.marker_style(static_cast<spectra::MarkerStyle>(ms_idx));
                }
            }

            // The end of a stem is a dot, whatever the marker style is.
            if (stem_s)
            {
                bool dots = stem_s->show_heads();
                if (widgets::toggle_field("Dots", dots))
                    doc_write("Change stem plot", [&] { stem_s->show_heads(dots); });
            }

            // Marker size: always there (greyed out without a marker), so
            // picking a marker does not push the rows below down under the
            // pointer (QA S4-13).  A scatter's markers are drawn at its
            // Point Size, so it has no Marker Size.
            if (line2d || stem_s)
            {
                ImGui::BeginDisabled(stem_s ? !stem_s->show_heads()
                                            : s.marker_style() == spectra::MarkerStyle::None);
                float msz = s.marker_size();
                if (widgets::slider_field("Marker Size", msz, 1.0f, 30.0f, "%.1f px"))
                {
                    s.marker_size(msz);
                }
                ImGui::EndDisabled();
            }

            // Opacity
            {
                float op = s.opacity();
                if (widgets::slider_field("Opacity", op, 0.0f, 1.0f, "%.2f"))
                {
                    if (figure_vm_)
                        figure_vm_->get_or_create_series_vm(&s).set_opacity(op);
                    else
                        s.opacity(op);
                }
            }

            // Type-specific controls
            if (auto* line = dynamic_cast<LineSeries*>(&s))
            {
                float w = line->width();
                if (widgets::slider_field("Line Width", w, 0.5f, 12.0f, "%.1f px"))
                {
                    line->width(w);
                }

                // Straight segments or steps (matplotlib drawstyle).
                static const char* draw_style_names[] = {"Lines",
                                                         "Steps (pre)",
                                                         "Steps (mid)",
                                                         "Steps (post)"};
                int                ds_idx             = static_cast<int>(line->draw_style());
                if (widgets::combo_field("Draw Style", ds_idx, draw_style_names, 4))
                {
                    line->draw_style(static_cast<spectra::DrawStyle>(ds_idx));
                }

                // Very dense lines: min/max per pixel column, every point, or density.
                static const char* dense_mode_names[] = {"Auto (min/max)",
                                                         "Every point",
                                                         "Density"};
                int                dm_idx             = static_cast<int>(line->dense_mode());
                if (widgets::combo_field("Dense Data", dm_idx, dense_mode_names, 3))
                {
                    line->dense_mode(static_cast<spectra::DenseLineMode>(dm_idx));
                }
            }
            if (auto* scatter = dynamic_cast<ScatterSeries*>(&s))
            {
                float sz = scatter->size();
                if (widgets::slider_field("Point Size", sz, 0.5f, 30.0f, "%.1f px"))
                {
                    scatter->size(sz);
                }
                // Per-point values: colour them through a colormap.
                if (!scatter->color_values_data().empty())
                    draw_colormap_controls(*scatter, doc_write_fn);
            }
            if (line3d)
            {
                float w = line3d->width();
                if (widgets::slider_field("Line Width", w, 0.5f, 12.0f, "%.1f px"))
                    doc_write("Change 3D line", [&] { line3d->width(w); });
                bool shade = line3d->depth_shade();
                if (widgets::toggle_field("Depth Shade", shade))
                    doc_write("Change 3D line", [&] { line3d->depth_shade(shade); });
            }
            if (scatter3d)
            {
                float sz = scatter3d->size();
                if (widgets::slider_field("Point Size", sz, 0.5f, 30.0f, "%.1f px"))
                    doc_write("Change 3D scatter", [&] { scatter3d->size(sz); });
                bool shade = scatter3d->depth_shade();
                if (widgets::toggle_field("Depth Shade", shade))
                    doc_write("Change 3D scatter", [&] { scatter3d->depth_shade(shade); });
                if (!scatter3d->color_values_data().empty())
                    draw_colormap_controls(*scatter3d, doc_write_fn);
            }
            if (surface)
                draw_surface_controls(*surface, doc_write_fn);
            if (mesh)
                draw_mesh_controls(*mesh, doc_write_fn);
            if (auto* image = dynamic_cast<ImageSeries*>(&s); image && !image->is_rgba())
                draw_colormap_controls(*image, doc_write_fn);
            if (auto* contour = dynamic_cast<ContourSeries*>(&s))
                draw_colormap_controls(*contour, doc_write_fn);

            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    track_series_edit(s, style_before);

    // ── Data Preview (sparkline)
    if (widgets::section_header("PREVIEW", &sec_preview_, font_heading_))
    {
        if (widgets::begin_animated_section("PREVIEW"))
        {
            widgets::begin_group("preview");
            draw_series_sparkline(s);
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Data Statistics
    if (widgets::section_header("DATA", &sec_stats_, font_heading_))
    {
        if (widgets::begin_animated_section("DATA"))
        {
            widgets::begin_group("data");
            draw_series_statistics(s);
            widgets::end_group();
            widgets::small_spacing();
            widgets::end_animated_section();
        }
    }

    // ── Back button
    widgets::section_spacing();
    if (widgets::button_field("Back to Series List"))
    {
        if (ctx_.figure)
        {
            ctx_.select_figure(ctx_.figure);
        }
        else
        {
            ctx_.clear();
        }
    }
}

// Series data and statistics: ui/data/series_statistics.hpp, shared with the
// Statistics table.
static void get_series_data(const Series&     s,
                            data::SampleView& x_data,
                            data::SampleView& y_data,
                            size_t&           count)
{
    series_xy_data(s, x_data, y_data, count);
}

// ─── Series Statistics ──────────────────────────────────────────────────────

// Line <-> Scatter <-> Bar: same data, label, colour and axes (S2-38).
// Histograms are a view of the values on axes of their own (Plot menu,
// series context menu); a histogram has no x values to switch back with.
void Inspector::draw_series_type_field(Series& s)
{
    const auto kind = plot_kind_of(s);
    if (!plot_as_fn_ || !kind || *kind == PlotKind::Histogram)
        return;
    static const char* type_names[] = {"Line", "Scatter", "Bar"};
    int                idx          = static_cast<int>(*kind);
    if (widgets::combo_field("Type", idx, type_names, 3) && idx != static_cast<int>(*kind))
    {
        plot_as_series_id_ = s.instance_id();
        plot_as_kind_      = static_cast<PlotKind>(idx);
    }
}

void Inspector::draw_histogram_bins_field(HistogramSeries& hist)
{
    int bins = hist.bins();
    if (widgets::int_drag_field("Bins", bins, 1, 1, HISTOGRAM_MAX_BINS) && bins != hist.bins())
        hist.bins(std::clamp(bins, 1, HISTOGRAM_MAX_BINS));
    const int auto_bins = histogram_auto_bins(hist.raw_values());
    if (auto_bins != hist.bins())
    {
        const std::string label = std::format("Automatic Bins ({})", auto_bins);
        if (widgets::button_field(label.c_str()))
            hist.bins(auto_bins);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Freedman-Diaconis rule, at least log2(n) + 1 bins (Sturges); "
                              "square root of the count when the middle half of the values "
                              "is one value");
    }
}

// A coordinate of data that covers @p span: enough digits to tell two values
// of it apart (epoch seconds), at least six.
static std::string stat_number(double value, double span)
{
    int digits = 6;
    if (span > 0.0 && std::isfinite(span) && value != 0.0)
        digits =
            std::clamp(static_cast<int>(std::ceil(std::log10(std::abs(value) / span))) + 4, 6, 15);
    return std::format("{:.{}g}", value, digits);
}

// 150000 -> "150,000"
static std::string stat_count(size_t n)
{
    std::string text = std::to_string(n);
    for (int i = static_cast<int>(text.size()) - 3; i > 0; i -= 3)
        text.insert(static_cast<size_t>(i), ",");
    return text;
}

void Inspector::draw_series_statistics(const Series& s)
{
    data::SampleView x_data;
    data::SampleView y_data;
    size_t           count = 0;
    get_series_data(s, x_data, y_data, count);

    // Point count with badge
    widgets::stat_row("Points", stat_count(count).c_str());

    if (count == 0)
        return;

    // Recompute only when series identity or data generation changes.
    const uint64_t sid = s.instance_id();
    const uint64_t gen = s.change_generation();
    if (cached_series_stats_.series_id != sid || cached_series_stats_.generation != gen)
    {
        const SeriesStatistics r = compute_series_statistics(s);
        CachedSeriesStats      st;
        st.series_id   = sid;
        st.generation  = gen;
        st.count       = count;
        st.x_finite    = r.x_finite;
        st.y_finite    = r.y_finite;
        st.y_nonfinite = r.y_nonfinite;
        st.xmin        = r.xmin;
        st.xmax        = r.xmax;
        st.x_mean      = r.x_mean;
        st.ymin        = r.ymin;
        st.ymax        = r.ymax;
        st.y_mean      = r.y_mean;
        st.y_median    = r.y_median;
        st.y_std       = r.y_std;
        st.y_rms       = r.y_rms;
        st.p05         = r.p05;
        st.p25         = r.p25;
        st.p75         = r.p75;
        st.p95         = r.p95;

        cached_series_stats_ = st;
    }

    const auto& st = cached_series_stats_;
    if (st.y_nonfinite > 0)
        widgets::stat_row("NaN / Inf", stat_count(st.y_nonfinite).c_str());

    widgets::small_spacing();
    widgets::separator_label("X Axis", font_heading_);
    widgets::small_spacing();

    if (st.x_finite > 0)
    {
        const double span = st.xmax - st.xmin;
        widgets::stat_row("Min", stat_number(st.xmin, span).c_str());
        widgets::stat_row("Max", stat_number(st.xmax, span).c_str());
        widgets::stat_row("Range", std::format("{:.6g}", span).c_str());
        widgets::stat_row("Mean", stat_number(st.x_mean, span).c_str());
    }

    widgets::small_spacing();
    widgets::separator_label("Y Axis", font_heading_);
    widgets::small_spacing();

    if (st.y_finite > 0)
    {
        const double span = st.ymax - st.ymin;
        widgets::stat_row("Min", stat_number(st.ymin, span).c_str());
        widgets::stat_row("Max", stat_number(st.ymax, span).c_str());
        widgets::stat_row("Range", std::format("{:.6g}", span).c_str());
        widgets::stat_row("Mean", stat_number(st.y_mean, span).c_str());
        widgets::stat_row("Median", stat_number(st.y_median, span).c_str());
        widgets::stat_row("Std (sample)", std::format("{:.6g}", st.y_std).c_str());
        widgets::stat_row("RMS", std::format("{:.6g}", st.y_rms).c_str());

        if (st.y_finite >= 4)
        {
            widgets::small_spacing();
            widgets::separator_label("Percentiles", font_heading_);
            widgets::small_spacing();

            widgets::stat_row("P5", stat_number(st.p05, span).c_str());
            widgets::stat_row("P25 (Q1)", stat_number(st.p25, span).c_str());
            widgets::stat_row("P75 (Q3)", stat_number(st.p75, span).c_str());
            widgets::stat_row("P95", stat_number(st.p95, span).c_str());
            widgets::stat_row("IQR", std::format("{:.6g}", st.p75 - st.p25).c_str());
        }

        widgets::small_spacing();
        if (ImGui::SmallButton("Copy Stats##series_stats"))
        {
            const std::string text =
                std::format("Series: {}\nPoints: {} (finite Y: {}, non-finite Y: {})\n"
                            "X: min={:.8g}, max={:.8g}, range={:.8g}, mean={:.8g}\n"
                            "Y: min={:.8g}, max={:.8g}, range={:.8g}, mean={:.8g}, median={:.8g}, "
                            "std(sample)={:.8g}, rms={:.8g}\n",
                            s.label().empty() ? "Unnamed" : s.label(),
                            st.count,
                            st.y_finite,
                            st.y_nonfinite,
                            st.xmin,
                            st.xmax,
                            st.xmax - st.xmin,
                            st.x_mean,
                            st.ymin,
                            st.ymax,
                            st.ymax - st.ymin,
                            st.y_mean,
                            st.y_median,
                            st.y_std,
                            st.y_rms);
            ImGui::SetClipboardText(text.c_str());
        }
    }
}

// ─── Series Sparkline ───────────────────────────────────────────────────────

// The samples of a preview: all of a short series, else the smallest and the
// largest of each of 100 slices in their order, so that a single spike shows.
static std::vector<float> sparkline_samples(const data::SampleView& y)
{
    constexpr size_t   SLICES = 100;
    std::vector<float> out;
    const size_t       n = y.size();
    if (n <= SLICES * 2)
    {
        for (size_t i = 0; i < n; ++i)
            out.push_back(static_cast<float>(y[i]));
        return out;
    }
    out.reserve(SLICES * 2);
    for (size_t slice = 0; slice < SLICES; ++slice)
    {
        const size_t end = (slice + 1) * n / SLICES;
        size_t       lo  = end;
        size_t       hi  = end;
        for (size_t i = slice * n / SLICES; i < end; ++i)
        {
            if (!std::isfinite(y[i]))
                continue;
            if (lo == end || y[i] < y[lo])
                lo = i;
            if (hi == end || y[i] > y[hi])
                hi = i;
        }
        if (lo == end)
            continue;
        out.push_back(static_cast<float>(y[std::min(lo, hi)]));
        out.push_back(static_cast<float>(y[std::max(lo, hi)]));
    }
    return out;
}

void Inspector::draw_series_sparkline(const Series& s)
{
    data::SampleView x_data;
    data::SampleView y_data;
    size_t           count = 0;
    get_series_data(s, x_data, y_data, count);

    if (y_data.empty())
    {
        widgets::info_row("Preview", "No data");
        return;
    }

    // Every sample is read: only when the series or its data changed.
    if (cached_sparkline_.series_id != s.instance_id()
        || cached_sparkline_.generation != s.change_generation())
        cached_sparkline_ = {s.instance_id(), s.change_generation(), sparkline_samples(y_data)};

    const auto&    sc = s.color();
    spectra::Color line_col{sc.r, sc.g, sc.b, sc.a};
    widgets::sparkline("##series_spark",
                       cached_sparkline_.samples,
                       -1.0f,
                       40.0f * overlay_scale(),
                       line_col);
}

// ─── Axes Statistics ────────────────────────────────────────────────────────

void Inspector::draw_axes_statistics(const Axes& ax)
{
    const size_t visible =
        static_cast<size_t>(std::count_if(ax.series().begin(),
                                          ax.series().end(),
                                          [](const auto& s) { return s && s->visible(); }));
    const AxesExtent& extent = axes_extent_.get(ax);

    widgets::stat_row("Visible", std::format("{} / {}", visible, ax.series().size()).c_str());
    widgets::stat_row("Total Points", stat_count(extent.points).c_str());

    if (extent.points > 0)
    {
        const auto range = [](const XRange& r)
        {
            const double span = r.hi - r.lo;
            return std::format("[{}, {}]", stat_number(r.lo, span), stat_number(r.hi, span));
        };
        widgets::small_spacing();

        if (extent.x.lo <= extent.x.hi)
        {
            widgets::stat_row("X Extent", range(extent.x).c_str());
        }
        if (extent.y.lo <= extent.y.hi)
        {
            widgets::stat_row("Y Extent", range(extent.y).c_str());
        }
    }
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
