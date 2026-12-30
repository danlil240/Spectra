#include "axes_context_menu_model.hpp"

#include <iterator>

#include "ui/commands/command_registry.hpp"
#include "ui/figures/spectrum_figure.hpp"

namespace spectra
{

namespace
{

class MenuBuilder
{
   public:
    explicit MenuBuilder(const CommandRegistry* registry) : registry_(registry) {}

    void separator()
    {
        if (!items_.empty() && items_.back().kind != AxesMenuItemKind::Separator)
            items_.push_back(AxesMenuItem{});
    }

    // Adds a registry command; `label` overrides the registry label when the
    // generic command name reads oddly in an axes-scoped menu.
    void command(const char* id, const char* label = nullptr, const std::string& blocked = {})
    {
        const Command* cmd = registry_ ? registry_->find(id) : nullptr;
        if (!cmd)
            return;
        AxesMenuItem item;
        item.kind       = AxesMenuItemKind::Command;
        item.label      = label ? label : cmd->label;
        item.shortcut   = cmd->shortcut;
        item.command_id = id;
        item.checked    = cmd->checked && cmd->checked();
        item.blocked    = blocked;
        items_.push_back(std::move(item));
    }

    void action(AxesMenuItemKind kind,
                std::string      label,
                const char*      shortcut_from = nullptr,
                bool             danger        = false)
    {
        std::string shortcut;
        if (shortcut_from && registry_)
        {
            if (const Command* cmd = registry_->find(shortcut_from))
                shortcut = cmd->shortcut;
        }
        AxesMenuItem item;
        item.kind     = kind;
        item.label    = std::move(label);
        item.shortcut = std::move(shortcut);
        item.danger   = danger;
        items_.push_back(std::move(item));
    }

    void submenu(std::string label, std::vector<AxesMenuItem> children)
    {
        AxesMenuItem item;
        item.kind     = AxesMenuItemKind::Submenu;
        item.label    = std::move(label);
        item.children = std::move(children);
        items_.push_back(std::move(item));
    }

    std::vector<AxesMenuItem> finish()
    {
        if (!items_.empty() && items_.back().kind == AxesMenuItemKind::Separator)
            items_.pop_back();
        return std::move(items_);
    }

   private:
    const CommandRegistry*    registry_;
    std::vector<AxesMenuItem> items_;
};

std::string counted(const char* verb, size_t n)
{
    if (n > 1)
        return std::string(verb) + " " + std::to_string(n) + " Series";
    return std::string(verb) + " Series";
}

AxesMenuItem choice(AxesMenuItemKind kind, const char* label, int value, bool checked)
{
    AxesMenuItem item;
    item.kind    = kind;
    item.label   = label;
    item.value   = value;
    item.checked = checked;
    return item;
}

std::vector<AxesMenuItem> scale_choices(AxesMenuItemKind kind, bool is_log)
{
    return {choice(kind, "Linear", 0, !is_log), choice(kind, "Log", 1, is_log)};
}

// Values are LegendPosition (include/spectra/figure.hpp); LegendPosition::None
// (4) is left out: "Show Legend" already covers hiding.
std::vector<AxesMenuItem> legend_choices(const AxesContextMenuState& state)
{
    std::vector<AxesMenuItem> items;
    items.push_back(
        choice(AxesMenuItemKind::LegendVisible, "Show Legend", 0, state.legend_visible));
    items.push_back(AxesMenuItem{});
    struct Pos
    {
        const char* label;
        int         value;
    };
    static constexpr Pos POSITIONS[] = {{"Best", 5},
                                        {"Top Right", 0},
                                        {"Top Left", 1},
                                        {"Bottom Right", 2},
                                        {"Bottom Left", 3},
                                        {"Outside Right", 6}};
    for (const Pos& p : POSITIONS)
        items.push_back(choice(AxesMenuItemKind::LegendPosition,
                               p.label,
                               p.value,
                               state.legend_position == p.value));
    return items;
}

// Values are SpectrumTimeUnit (ui/figures/spectrum_figure.hpp).
std::vector<AxesMenuItem> time_unit_choices(const AxesContextMenuState& state)
{
    const std::string auto_label = "Auto (" + state.spectrum_auto_unit + ", from the x label)";
    std::vector<AxesMenuItem> items;
    items.push_back(choice(AxesMenuItemKind::SpectrumTimeUnit,
                           auto_label.c_str(),
                           0,
                           state.spectrum_time_unit == 0));
    items.push_back(AxesMenuItem{});
    for (int k = 1; k <= 4; ++k)
        items.push_back(choice(AxesMenuItemKind::SpectrumTimeUnit,
                               spectrum_time_unit_name(static_cast<SpectrumTimeUnit>(k)),
                               k,
                               state.spectrum_time_unit == k));
    return items;
}

}   // namespace

std::vector<AxesMenuItem> build_axes_context_menu(const AxesContextMenuState& state,
                                                  const CommandRegistry*      registry)
{
    MenuBuilder m(registry);
    // On a series, the selection items stay at the top level, under one row for
    // its spectrum, and the subplot's items (m) fold into one submenu (QA round 2
    // smoke test).
    const bool   on_series = !state.subplot_submenu.empty();
    MenuBuilder  selection(registry);
    MenuBuilder  spectrum(registry);
    MenuBuilder& sel  = on_series ? selection : m;
    MenuBuilder& spec = on_series ? spectrum : m;

    // ── Styling first: what people right-click a plot for ────────────────
    if (state.has_inspector)
        m.action(AxesMenuItemKind::AxesProperties, "Axes Properties...");
    if (!state.is_3d)
    {
        m.submenu("Y Scale", scale_choices(AxesMenuItemKind::YScale, state.y_log));
        m.submenu("X Scale", scale_choices(AxesMenuItemKind::XScale, state.x_log));
        m.submenu("Legend", legend_choices(state));
    }
    m.separator();

    // ── 2D or 3D ─────────────────────────────────────────────────────────
    if (state.show_3d)
        m.command("view.show_3d", "Show in 3D", state.show_3d_blocked);
    if (state.show_2d)
    {
        static constexpr const char* IDS[]    = {"view.show_xy", "view.show_xz", "view.show_yz"};
        static constexpr const char* LABELS[] = {"XY", "XZ", "YZ"};
        MenuBuilder                  planes(registry);
        for (int i = 0; i < 3; ++i)
            if (i != state.flat_plane)
                planes.command(IDS[i], LABELS[i], state.show_2d_blocked);
        if (std::vector<AxesMenuItem> children = planes.finish(); !children.empty())
            m.submenu(state.is_3d ? "Show in 2D" : "Show Another Plane", std::move(children));
    }
    m.separator();

    // ── Series under the cursor / selection ──────────────────────────────
    if (state.has_series_clipboard)
    {
        if (state.selected_series > 0)
        {
            sel.action(AxesMenuItemKind::CopySeries,
                       counted("Copy", state.selected_series),
                       "series.copy");
            sel.action(AxesMenuItemKind::CutSeries,
                       counted("Cut", state.selected_series),
                       "series.cut");
            sel.action(AxesMenuItemKind::DeleteSeries,
                       counted("Delete", state.selected_series),
                       "series.delete",
                       true);
        }
        if (state.clipboard_series > 0)
        {
            sel.action(AxesMenuItemKind::PasteSeries,
                       counted("Paste", state.clipboard_series),
                       "series.paste");
        }
        sel.separator();
    }
    if (state.spectrum_views)
    {
        spec.command("data.show_spectrum");
        spec.command("data.show_spectrogram");
        if (registry && registry->find("data.show_spectrum"))
            spec.submenu("Spectrum Time Unit", time_unit_choices(state));
        spec.command("data.spectrum_options");
        spec.separator();
    }
    else if (state.spectrum_figure)
    {
        spec.command("data.spectrum_options");
        spec.separator();
    }

    // ── View ─────────────────────────────────────────────────────────────
    m.command("view.autofit");
    m.command("view.reset");
    if (!state.is_3d)
    {
        m.command("view.fit_y_visible");
        m.command("view.keep_y_fitted");
        m.command("view.back");
        m.command("view.forward");
    }
    m.command("view.toggle_grid", "Grid");
    m.command("view.toggle_legend", "Legend");
    if (!state.is_3d)
    {
        m.command("view.toggle_crosshair", "Crosshair");
        m.command("view.toggle_compare_at_x", "Compare at X");
    }
    else
    {
        m.command("view.toggle_spikes_3d", "Spike Lines");
        m.separator();
        m.command("view.3d_iso", "Isometric View");
        m.command("view.3d_top", "Top View");
        m.command("view.3d_front", "Front View");
        m.command("view.3d_right", "Right View");
        m.command("view.3d_toggle_projection", "Toggle Perspective / Orthographic");
        m.command("view.3d_equal_aspect", "Equal Aspect");
    }
    if (!state.is_3d)
    {
        m.command("axes.toggle_x_datetime", "X Axis as Date/Time");
        if (state.shows_dates)
        {
            MenuBuilder zones(registry);
            zones.command("axes.time_zone_data", "As in the Data");
            zones.command("axes.time_zone_utc", "UTC");
            zones.command("axes.time_zone_local", "Local Time");
            zones.separator();
            if (state.has_inspector)
                zones.command("axes.edit_properties", "Other...");
            if (std::vector<AxesMenuItem> children = zones.finish(); !children.empty())
                m.submenu("Time Zone", std::move(children));
        }
        m.separator();
        m.command("figure.add_subplot_below");
        m.command("figure.add_subplot_right");
    }
    m.separator();

    // ── Axis linking (only meaningful with several axes) ─────────────────
    // One "Link Axes" row instead of five, so the menu fits an 800 px window (QA S7-13).
    if (state.has_multiple_axes)
    {
        std::vector<AxesMenuItem> link;
        auto                      add = [&](AxesMenuItemKind kind, const char* label, bool danger)
        {
            AxesMenuItem item;
            item.kind   = kind;
            item.label  = label;
            item.danger = danger;
            link.push_back(std::move(item));
        };
        if (state.is_3d)
            add(AxesMenuItemKind::Link3D, "Link 3D Axes (XYZ)", false);
        else
        {
            add(AxesMenuItemKind::LinkX, "Link X Axes", false);
            add(AxesMenuItemKind::LinkY, "Link Y Axes", false);
            add(AxesMenuItemKind::LinkBoth, "Link All Axes", false);
        }
        link.push_back(AxesMenuItem{});
        if (state.is_linked)
        {
            add(AxesMenuItemKind::LinkGroupsInfo, "", false);
            add(AxesMenuItemKind::UnlinkThis, "Unlink This Subplot", true);
        }
        add(AxesMenuItemKind::UnlinkAll, "Unlink All", true);
        m.submenu("Link Axes", std::move(link));
        m.separator();
    }

    // ── Image / export ───────────────────────────────────────────────────
    m.command("file.copy_to_clipboard");
    if (state.is_3d)
        m.command("file.export_png", "Export PNG...");
    else
    {
        // The formats in one "Export" row.
        MenuBuilder exports(registry);
        exports.command("file.export_png", "PNG...");
        exports.command("file.export_svg", "SVG...");
        exports.command("file.export_pdf", "PDF...");
        exports.command("file.export_html", "Interactive HTML...");
        std::vector<AxesMenuItem> children = exports.finish();
        if (children.size() == 1)
        {
            const std::string label = "Export " + children[0].label;
            m.command(children[0].command_id.c_str(), label.c_str());
        }
        else if (!children.empty())
            m.submenu("Export", std::move(children));
    }
    if (!on_series)
        return m.finish();
    std::vector<AxesMenuItem> items;
    auto                      append = [&items](std::vector<AxesMenuItem> part)
    {
        if (part.empty())
            return;
        if (!items.empty())
            items.push_back(AxesMenuItem{});
        items.insert(items.end(),
                     std::make_move_iterator(part.begin()),
                     std::make_move_iterator(part.end()));
    };
    std::vector<AxesMenuItem> spectra = spectrum.finish();
    if (spectra.size() > 1)
    {
        AxesMenuItem row;
        row.kind     = AxesMenuItemKind::Submenu;
        row.label    = "Spectrum";
        row.children = std::move(spectra);
        spectra      = {std::move(row)};
    }
    append(std::move(spectra));
    append(selection.finish());
    AxesMenuItem subplot;
    subplot.kind     = AxesMenuItemKind::Submenu;
    subplot.label    = state.subplot_submenu;
    subplot.children = m.finish();
    append({std::move(subplot)});
    return items;
}

}   // namespace spectra
