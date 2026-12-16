// imgui_plot_types.cpp — Plot as Line / Scatter / Bar / Histogram from the
// GUI (S2-38): the Plot menu and palette commands, the series context menu's
// "Plot as" submenu and the Inspector's type switch all end up here.

#ifdef SPECTRA_USE_IMGUI

    #include <spectra/series_stats.hpp>

    #include <algorithm>

    #include "imgui_integration_internal.hpp"
    #include "ui/commands/plot_kind.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/ui_interaction_log.hpp"

namespace spectra
{

PlotAsTargets ImGuiIntegration::plot_as_targets()
{
    return resolve_plot_as_targets(selection_ctx_, current_figure_, transform_current_plot());
}

std::string ImGuiIntegration::plot_as_menu_reason(PlotKind kind)
{
    if (!current_figure_)
        return "No figure is open";
    const PlotAsTargets t = plot_as_targets();
    if (t.targets.empty())
        return "No line, scatter or bar series in the current plot";
    if (t.needs_selection())
        return "Select the series first (click a line, Shift+click for more)";
    std::string first_reason;
    for (const auto& target : t.targets)
    {
        std::string why = plot_as_blocked_reason(*target.series, kind);
        if (why.empty())
            return {};
        if (first_reason.empty())
            first_reason = std::move(why);
    }
    return first_reason;
}

std::string ImGuiIntegration::plot_as_applies_to()
{
    if (!current_figure_)
        return "Applies to: no figure is open";
    return describe_plot_as_targets(plot_as_targets());
}

void ImGuiIntegration::plot_targets_as(PlotKind kind)
{
    if (!current_figure_)
        return;
    const std::string why = plot_as_menu_reason(kind);
    if (!why.empty())
    {
        if (toasts_)
            toasts_->warning(std::string("Cannot plot as ") + plot_kind_name(kind), why);
        return;
    }
    plot_series_as(*current_figure_, plot_as_targets().targets, kind);
}

bool ImGuiIntegration::plot_series_as(Figure&                          figure,
                                      const std::vector<PlotAsTarget>& series,
                                      PlotKind                         kind)
{
    const std::string         what = std::string("Plot as ") + plot_kind_name(kind);
    std::string               blocked;
    std::vector<PlotAsTarget> ok;
    for (const auto& t : series)
    {
        if (!t.axes || !t.series)
            continue;
        std::string why = plot_as_blocked_reason(*t.series, kind);
        if (why.empty())
            ok.push_back(t);
        else if (blocked.empty())
            blocked = std::move(why);
    }
    if (ok.empty())
    {
        if (toasts_)
            toasts_->warning("Cannot " + what, blocked);
        return false;
    }
    const FigureId fig_id = series_ops::find_axes(series_ops_host_, ok.front().axes).figure;

    if (kind != PlotKind::Histogram)
    {
        // Same samples, drawn another way, in the same place: one undo step.
        std::vector<series_ops::Replacement> list;
        for (const auto& t : ok)
            if (auto snap = snapshot_as(*t.series, kind))
                list.push_back({{series_ops::find_axes(series_ops_host_, t.axes), t.series},
                                std::move(*snap)});
        const bool was_selected = selection_ctx_.type == ui::SelectionType::Series
                                  && std::any_of(ok.begin(),
                                                 ok.end(),
                                                 [this](const PlotAsTarget& t)
                                                 { return selection_ctx_.is_selected(t.series); });
        const auto made = series_ops::replace_series(series_ops_host_, list, what);
        if (made.empty())
            return false;
        // The old series are gone at the end of the frame: the selection (and
        // so the Inspector) moves to the new ones.
        if (was_selected)
        {
            select_only_series(figure, made.front());
            for (size_t i = 1; i < made.size(); ++i)
                for (size_t a = 0; a < figure.axes().size(); ++a)
                {
                    Axes* ax = figure.axes()[a].get();
                    if (!ax)
                        continue;
                    const auto& sv = ax->series();
                    for (size_t k = 0; k < sv.size(); ++k)
                        if (sv[k].get() == made[i])
                            selection_ctx_.add_series(&figure,
                                                      ax,
                                                      ax,
                                                      static_cast<int>(a),
                                                      made[i],
                                                      static_cast<int>(k));
                }
        }
        ui::log_ui_action("plot_as", plot_kind_name(kind), "ok");
        if (!blocked.empty() && toasts_)
            toasts_->warning("Some series were left as they are", blocked);
        return true;
    }

    // Histogram: a new view of the values next to the original plot.
    std::vector<SeriesSnapshot> snaps;
    for (const auto& t : ok)
        if (auto snap = snapshot_as(*t.series, kind))
            snaps.push_back(std::move(*snap));
    if (snaps.size() > 1)
        for (auto& s : snaps)
            s.fill.fill_alpha = 0.5f;   // overlaid: see through each other
    const std::string values_label = ok.size() == 1 && !ok.front().series->label().empty()
                                         ? ok.front().series->label()
                                         : std::string("Value");
    auto place = [host = series_ops_host_, snaps, values_label, what](FigureId id, Axes* ax)
    {
        const bool fresh = ax->series().empty();
        series_ops::add_series(host, {id, ax}, snaps, what);
        if (fresh)
        {
            prepare_histogram_axes(*ax, values_label);
            ax->auto_fit();
        }
    };
    if (Axes* hax = histogram_axes(figure, ok.front().axes))
    {
        place(fig_id, hax);
    }
    else if (new_figure_fn_)
    {
        // No room for an unrelated subplot here: a figure of its own.
        new_figure_fn_(
            [host = series_ops_host_, place](FigureId id)
            {
                Figure* fig = host.figure ? host.figure(id) : nullptr;
                if (!fig)
                    return;
                Axes* ax = fig->axes().empty() || !fig->axes()[0] ? &fig->subplot(1, 1, 1)
                                                                  : fig->axes_mut()[0].get();
                place(id, ax);
            });
    }
    else
    {
        if (toasts_)
            toasts_->warning("Cannot " + what, "This figure has no room for another subplot");
        return false;
    }
    ui::log_ui_action("plot_as", plot_kind_name(kind), "ok");
    return true;
}

void ImGuiIntegration::draw_series_plot_as_menu(Figure&   figure,
                                                AxesBase* owner,
                                                Series*   target,
                                                float     item_h)
{
    auto* ax = dynamic_cast<Axes*>(owner);
    if (!ax || !target || !plot_kind_of(*target))
        return;
    // Same row height as the Selectable items around it.
    const float pad = std::max(0.0f, (item_h - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, pad));
    ImGui::AlignTextToFramePadding();
    const bool open = ImGui::BeginMenu("Plot as##series_ctx_plot_as");
    ImGui::PopStyleVar();
    if (!open)
        return;
    const auto current = plot_kind_of(*target);
    for (PlotKind kind : ALL_PLOT_KINDS)
    {
        const std::string why     = plot_as_blocked_reason(*target, kind);
        const bool        is_this = current && *current == kind;
        if (ImGui::MenuItem(plot_kind_name(kind), nullptr, is_this, why.empty()))
        {
            ui::log_ui_action("axes_context_menu", "series_plot_as", "ok");
            plot_series_as(figure, {{ax, target}}, kind);
            context_menu_series_ = nullptr;
            ImGui::CloseCurrentPopup();
        }
        if (!why.empty() && !is_this && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", why.c_str());
    }
    ImGui::EndMenu();
}

void ImGuiIntegration::plot_inspected_series_as(Series& s, PlotKind kind)
{
    if (!current_figure_)
        return;
    for (auto& ax : current_figure_->axes_mut())
        if (ax && series_ops::axes_owns_series(*ax, &s))
        {
            plot_series_as(*current_figure_, {{ax.get(), &s}}, kind);
            // Runs inside Inspector::draw(), whose context is read back after
            // it: hand it the new series, or the selection snaps back to the
            // old one (removed at the end of the frame).
            inspector_.set_context(selection_ctx_);
            return;
        }
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
