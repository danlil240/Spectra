#include <algorithm>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

#include "ui/commands/command_registry.hpp"
#include "ui/imgui/axes_context_menu_model.hpp"

using namespace spectra;

namespace
{

void register_menu_commands(CommandRegistry& reg)
{
    auto add = [&](const char* id, const char* label, const char* shortcut)
    { reg.register_command(id, label, []() {}, shortcut, "Test"); };
    add("view.autofit", "Fit Active Axes", "A");
    add("view.reset", "Reset View", "R");
    add("view.toggle_grid", "Toggle Grid", "G");
    add("view.toggle_legend", "Toggle Legend", "L");
    add("view.toggle_crosshair", "Toggle Crosshair", "C");
    add("view.toggle_spikes_3d", "Toggle 3D Spike Lines", "");
    add("file.copy_to_clipboard", "Copy as Image", "Ctrl+Shift+C");
    add("file.export_png", "Export PNG", "Ctrl+S");
    add("file.export_svg", "Export SVG", "Ctrl+Shift+S");
    add("file.export_pdf", "Export PDF", "");
    add("file.export_html", "Export Interactive HTML", "");
    add("series.copy", "Copy Series", "Ctrl+C");
    add("series.cut", "Cut Series", "Ctrl+X");
    add("series.delete", "Delete Series", "Delete");
    add("series.paste", "Paste Series", "Ctrl+V");
    add("data.show_spectrum", "Show Spectrum", "");
    add("data.show_spectrogram", "Show Spectrogram", "");
    add("data.spectrum_options", "Spectrum Options...", "");
}

// Both look into submenus (Link Axes, Export) too.
const AxesMenuItem* find_command(const std::vector<AxesMenuItem>& items, const std::string& id)
{
    for (const auto& it : items)
    {
        if (it.kind == AxesMenuItemKind::Command && it.command_id == id)
            return &it;
        if (const AxesMenuItem* in = find_command(it.children, id))
            return in;
    }
    return nullptr;
}

const AxesMenuItem* find_kind(const std::vector<AxesMenuItem>& items, AxesMenuItemKind kind)
{
    for (const auto& it : items)
    {
        if (it.kind == kind)
            return &it;
        if (const AxesMenuItem* in = find_kind(it.children, kind))
            return in;
    }
    return nullptr;
}

const AxesMenuItem* find_submenu(const std::vector<AxesMenuItem>& items, const std::string& label)
{
    for (const auto& it : items)
        if (it.kind == AxesMenuItemKind::Submenu && it.label == label)
            return &it;
    return nullptr;
}

size_t count_actions(const std::vector<AxesMenuItem>& items)
{
    return static_cast<size_t>(std::count_if(items.begin(),
                                             items.end(),
                                             [](const AxesMenuItem& it)
                                             { return it.kind != AxesMenuItemKind::Separator; }));
}

void expect_well_formed_separators(const std::vector<AxesMenuItem>& items)
{
    ASSERT_FALSE(items.empty());
    EXPECT_NE(items.front().kind, AxesMenuItemKind::Separator);
    EXPECT_NE(items.back().kind, AxesMenuItemKind::Separator);
    for (size_t i = 1; i < items.size(); ++i)
    {
        EXPECT_FALSE(items[i].kind == AxesMenuItemKind::Separator
                     && items[i - 1].kind == AxesMenuItemKind::Separator)
            << "double separator at " << i;
    }
}

}   // namespace

// Regression for P0-4: a single 2D axes with nothing selected used to show an
// empty menu because every item was gated on multiple axes or a selection.
TEST(AxesContextMenu, SingleAxesNoSelectionHasUsefulActions)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.has_series_clipboard = true;
    auto items              = build_axes_context_menu(st, &reg);

    expect_well_formed_separators(items);
    EXPECT_GE(count_actions(items), 7u);
    for (const char* id : {"view.autofit",
                           "view.reset",
                           "view.toggle_grid",
                           "view.toggle_legend",
                           "file.copy_to_clipboard",
                           "file.export_png",
                           "file.export_svg",
                           "file.export_pdf",
                           "file.export_html"})
    {
        EXPECT_NE(find_command(items, id), nullptr) << id;
    }
    EXPECT_NE(find_kind(items, AxesMenuItemKind::AxesProperties), nullptr);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::LinkX), nullptr);
    EXPECT_EQ(find_command(items, "view.toggle_spikes_3d"), nullptr);   // 3D only
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::CopySeries), nullptr);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::PasteSeries), nullptr);
}

// The other form of the plot: planes for a 3D one, 3D for a 2D one that has what it takes.
TEST(AxesContextMenu, OffersTheOtherDimension)
{
    CommandRegistry reg;
    register_menu_commands(reg);
    for (const char* id : {"view.show_xy", "view.show_xz", "view.show_yz", "view.show_3d"})
        reg.register_command(id, id, []() {});

    auto items = build_axes_context_menu({}, &reg);
    EXPECT_EQ(find_command(items, "view.show_3d"), nullptr);
    EXPECT_EQ(find_command(items, "view.show_xy"), nullptr);

    AxesContextMenuState st;
    st.is_3d            = true;
    st.show_2d          = true;
    items               = build_axes_context_menu(st, &reg);
    const auto* flatten = find_submenu(items, "Show in 2D");
    ASSERT_NE(flatten, nullptr);
    EXPECT_EQ(flatten->children.size(), 3u);
    EXPECT_EQ(find_command(items, "view.show_3d"), nullptr);
    expect_well_formed_separators(items);

    st            = {};
    st.show_2d    = true;
    st.flat_plane = 1;
    st.show_3d    = true;
    items         = build_axes_context_menu(st, &reg);
    ASSERT_NE(find_command(items, "view.show_3d"), nullptr);
    EXPECT_EQ(find_command(items, "view.show_3d")->blocked, "");
    EXPECT_NE(find_command(items, "view.show_xy"), nullptr);
    EXPECT_EQ(find_command(items, "view.show_xz"), nullptr) << "it shows that one";
    EXPECT_NE(find_command(items, "view.show_yz"), nullptr);

    st                 = {};
    st.show_3d         = true;
    st.show_3d_blocked = "why";
    items              = build_axes_context_menu(st, &reg);
    ASSERT_NE(find_command(items, "view.show_3d"), nullptr);
    EXPECT_EQ(find_command(items, "view.show_3d")->blocked, "why");
}

TEST(AxesContextMenu, CommandItemsCarryRegistryShortcuts)
{
    CommandRegistry reg;
    register_menu_commands(reg);
    auto items = build_axes_context_menu({}, &reg);

    const auto* grid = find_command(items, "view.toggle_grid");
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(grid->label, "Grid");
    EXPECT_FALSE(grid->checked);
    EXPECT_EQ(grid->shortcut, "G");

    const auto* fit = find_command(items, "view.autofit");
    ASSERT_NE(fit, nullptr);
    EXPECT_EQ(fit->shortcut, "A");
    EXPECT_EQ(fit->label, "Fit Active Axes");   // the menu and palette name (S6-24)
}

// The entry shows whether it is on, so the name needs no "Toggle".
TEST(AxesContextMenu, AnEntryThatIsOnHasACheckMark)
{
    CommandRegistry reg;
    register_menu_commands(reg);
    bool grid_on = true;
    reg.set_checked("view.toggle_grid", [&grid_on]() { return grid_on; });
    for (const bool on : {true, false})
    {
        grid_on          = on;
        const auto items = build_axes_context_menu({}, &reg);
        EXPECT_EQ(find_command(items, "view.toggle_grid")->checked, on);
        EXPECT_FALSE(find_command(items, "view.toggle_legend")->checked);
    }
}

TEST(AxesContextMenu, MissingCommandsAreSkipped)
{
    CommandRegistry reg;
    reg.register_command("view.reset", "Reset View", []() {}, "R");
    auto items = build_axes_context_menu({}, &reg);

    EXPECT_NE(find_command(items, "view.reset"), nullptr);
    EXPECT_EQ(find_command(items, "view.toggle_grid"), nullptr);
    expect_well_formed_separators(items);

    auto no_registry = build_axes_context_menu({}, nullptr);
    EXPECT_EQ(find_kind(no_registry, AxesMenuItemKind::Command), nullptr);
    // Properties does not depend on the registry
    EXPECT_NE(find_kind(no_registry, AxesMenuItemKind::AxesProperties), nullptr);
    expect_well_formed_separators(no_registry);
}

TEST(AxesContextMenu, AnAppWithoutInspectorHasNoPropertiesItem)
{
    CommandRegistry reg;
    register_menu_commands(reg);
    AxesContextMenuState st;
    st.has_inspector = false;
    const auto items = build_axes_context_menu(st, &reg);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::AxesProperties), nullptr);
    expect_well_formed_separators(items);
}

TEST(AxesContextMenu, SeriesSelectionAddsSeriesActions)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.has_series_clipboard = true;
    st.selected_series      = 1;
    auto items              = build_axes_context_menu(st, &reg);

    const auto* copy = find_kind(items, AxesMenuItemKind::CopySeries);
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy->label, "Copy Series");
    EXPECT_EQ(copy->shortcut, "Ctrl+C");
    const auto* del = find_kind(items, AxesMenuItemKind::DeleteSeries);
    ASSERT_NE(del, nullptr);
    EXPECT_TRUE(del->danger);
    // Styling leads the menu; the selection actions follow its separator.
    EXPECT_EQ(items.front().kind, AxesMenuItemKind::AxesProperties);

    st.selected_series  = 3;
    st.clipboard_series = 2;
    items               = build_axes_context_menu(st, &reg);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::CutSeries)->label, "Cut 3 Series");
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::PasteSeries)->label, "Paste 2 Series");
    expect_well_formed_separators(items);
}

TEST(AxesContextMenu, SpectrumItemsOnlyWhenOffered)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.has_series_clipboard = true;
    st.selected_series      = 1;
    auto items              = build_axes_context_menu(st, &reg);
    EXPECT_EQ(find_command(items, "data.show_spectrum"), nullptr);
    EXPECT_EQ(find_command(items, "data.show_spectrogram"), nullptr);

    st.spectrum_views    = true;
    items                = build_axes_context_menu(st, &reg);
    const auto* spectrum = find_command(items, "data.show_spectrum");
    ASSERT_NE(spectrum, nullptr);
    EXPECT_EQ(spectrum->label, "Show Spectrum");
    EXPECT_NE(find_command(items, "data.show_spectrogram"), nullptr);
    expect_well_formed_separators(items);

    // S5-08: the unit of x, Auto naming what the axis label gives.
    st.spectrum_auto_unit         = "ms";
    st.spectrum_time_unit         = 0;
    items                         = build_axes_context_menu(st, &reg);
    const AxesMenuItem* unit_menu = nullptr;
    for (const auto& it : items)
        if (it.kind == AxesMenuItemKind::Submenu && it.label == "Spectrum Time Unit")
            unit_menu = &it;
    ASSERT_NE(unit_menu, nullptr);
    std::vector<std::pair<int, bool>> choices;
    for (const auto& c : unit_menu->children)
    {
        if (c.kind == AxesMenuItemKind::Separator)
            continue;
        EXPECT_EQ(c.kind, AxesMenuItemKind::SpectrumTimeUnit);
        choices.emplace_back(c.value, c.checked);
    }
    EXPECT_EQ(choices,
              (std::vector<std::pair<int, bool>>{{0, true},
                                                 {1, false},
                                                 {2, false},
                                                 {3, false},
                                                 {4, false}}));
    EXPECT_EQ(unit_menu->children.front().label, "Auto (ms, from the x label)");

    // An app without the commands (no registry entry) gets no items.
    CommandRegistry bare;
    items = build_axes_context_menu(st, &bare);
    EXPECT_EQ(find_command(items, "data.show_spectrum"), nullptr);
}

// S5-10: Spectrum Options... next to Show Spectrum, and on a spectrum tab
// (where nothing is selected) on its own.
TEST(AxesContextMenu, SpectrumOptionsWithTheSpectrumItemsAndOnSpectrumTabs)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    auto                 items = build_axes_context_menu(st, &reg);
    EXPECT_EQ(find_command(items, "data.spectrum_options"), nullptr);

    st.spectrum_views = true;
    items             = build_axes_context_menu(st, &reg);
    EXPECT_NE(find_command(items, "data.spectrum_options"), nullptr);

    st.spectrum_views  = false;
    st.spectrum_figure = true;
    items              = build_axes_context_menu(st, &reg);
    const auto* opts   = find_command(items, "data.spectrum_options");
    ASSERT_NE(opts, nullptr);
    EXPECT_EQ(opts->label, "Spectrum Options...");
    EXPECT_EQ(find_command(items, "data.show_spectrum"), nullptr);
    expect_well_formed_separators(items);
}

TEST(AxesContextMenu, MultipleAxesAddsLinkActions)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.has_multiple_axes = true;
    auto items           = build_axes_context_menu(st, &reg);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::LinkX), nullptr);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::LinkY), nullptr);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::LinkBoth), nullptr);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::UnlinkAll), nullptr);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::UnlinkThis), nullptr);

    st.is_linked = true;
    items        = build_axes_context_menu(st, &reg);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::UnlinkThis), nullptr);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::LinkGroupsInfo), nullptr);
    expect_well_formed_separators(items);
}

TEST(AxesContextMenu, Axes3DMenu)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.is_3d             = true;
    st.has_multiple_axes = true;
    auto items           = build_axes_context_menu(st, &reg);

    expect_well_formed_separators(items);
    EXPECT_NE(find_command(items, "view.autofit"), nullptr);
    EXPECT_NE(find_command(items, "view.reset"), nullptr);
    EXPECT_NE(find_command(items, "view.toggle_grid"), nullptr);
    EXPECT_NE(find_command(items, "file.export_png"), nullptr);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::Link3D), nullptr);
    EXPECT_NE(find_command(items, "view.toggle_spikes_3d"), nullptr);
    EXPECT_NE(find_command(items, "view.toggle_legend"), nullptr);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::LinkX), nullptr);
    // 2D-only items
    EXPECT_EQ(find_command(items, "view.toggle_crosshair"), nullptr);
    EXPECT_EQ(find_command(items, "file.export_svg"), nullptr);
    EXPECT_EQ(find_command(items, "file.export_pdf"), nullptr);
    // The inspector has a 3D axes page, so 3D axes offer it too (issue #105).
    EXPECT_NE(find_kind(items, AxesMenuItemKind::AxesProperties), nullptr);
}

// QA 2026-12: "Axes Properties..." was the last of ~17 items and there was no
// scale or legend control in the menu.
TEST(AxesContextMenu, StylingComesFirstWithScaleAndLegendSubmenus)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.y_log           = true;
    st.legend_visible  = true;
    st.legend_position = 5;   // LegendPosition::Best
    const auto items   = build_axes_context_menu(st, &reg);
    expect_well_formed_separators(items);

    ASSERT_GE(items.size(), 4u);
    EXPECT_EQ(items[0].kind, AxesMenuItemKind::AxesProperties);
    ASSERT_EQ(items[1].kind, AxesMenuItemKind::Submenu);
    EXPECT_EQ(items[1].label, "Y Scale");
    ASSERT_EQ(items[1].children.size(), 2u);
    EXPECT_EQ(items[1].children[0].kind, AxesMenuItemKind::YScale);
    EXPECT_EQ(items[1].children[0].label, "Linear");
    EXPECT_FALSE(items[1].children[0].checked);
    EXPECT_EQ(items[1].children[1].value, 1);
    EXPECT_TRUE(items[1].children[1].checked);   // y is log
    ASSERT_EQ(items[2].kind, AxesMenuItemKind::Submenu);
    EXPECT_EQ(items[2].label, "X Scale");
    EXPECT_TRUE(items[2].children[0].checked);   // x is linear
    ASSERT_EQ(items[3].kind, AxesMenuItemKind::Submenu);
    EXPECT_EQ(items[3].label, "Legend");

    const auto& legend = items[3].children;
    ASSERT_FALSE(legend.empty());
    EXPECT_EQ(legend.front().kind, AxesMenuItemKind::LegendVisible);
    EXPECT_TRUE(legend.front().checked);
    int checked_positions = 0;
    for (const auto& c : legend)
    {
        if (c.kind != AxesMenuItemKind::LegendPosition)
            continue;
        EXPECT_NE(c.value, 4) << "LegendPosition::None duplicates Show Legend";
        if (c.checked)
        {
            ++checked_positions;
            EXPECT_EQ(c.label, "Best");
        }
    }
    EXPECT_EQ(checked_positions, 1);
}

TEST(AxesContextMenu, Axes3DHasNoScaleSubmenus)
{
    AxesContextMenuState st;
    st.is_3d         = true;
    const auto items = build_axes_context_menu(st, nullptr);
    EXPECT_EQ(find_kind(items, AxesMenuItemKind::Submenu), nullptr);
    EXPECT_EQ(items.front().kind, AxesMenuItemKind::AxesProperties);
}

// QA S7-13: with several subplots the menu had 3 Link, 2 Unlink and 4 image rows and ran
// past the bottom of an 800 px window.  Linking and the export formats are one row each.
TEST(AxesContextMenu, LinkAndExportItemsSitInSubmenus)
{
    CommandRegistry reg;
    register_menu_commands(reg);

    AxesContextMenuState st;
    st.has_multiple_axes    = true;
    st.is_linked            = true;
    st.has_series_clipboard = true;
    const auto items        = build_axes_context_menu(st, &reg);
    expect_well_formed_separators(items);

    for (const auto& it : items)
    {
        EXPECT_NE(it.kind, AxesMenuItemKind::LinkX);
        EXPECT_NE(it.kind, AxesMenuItemKind::UnlinkAll);
        EXPECT_NE(it.kind, AxesMenuItemKind::UnlinkThis);
        EXPECT_NE(it.command_id, "file.export_png");
        EXPECT_NE(it.command_id, "file.export_svg");
    }
    const AxesMenuItem* link = find_submenu(items, "Link Axes");
    ASSERT_NE(link, nullptr);
    EXPECT_NE(find_kind(link->children, AxesMenuItemKind::LinkX), nullptr);
    EXPECT_NE(find_kind(link->children, AxesMenuItemKind::UnlinkThis), nullptr);
    EXPECT_NE(find_kind(link->children, AxesMenuItemKind::UnlinkAll), nullptr);
    const AxesMenuItem* exports = find_submenu(items, "Export");
    ASSERT_NE(exports, nullptr);
    ASSERT_EQ(exports->children.size(), 4u);
    EXPECT_EQ(exports->children[0].label, "PNG...");
    EXPECT_EQ(exports->children[0].shortcut, "Ctrl+S");
    EXPECT_NE(find_command(items, "file.copy_to_clipboard"), nullptr);   // still one click
    EXPECT_LE(count_actions(items), 14u);

    // 3D has one format: a plain row, no one-item submenu.
    st.is_3d       = true;
    const auto i3d = build_axes_context_menu(st, &reg);
    EXPECT_EQ(find_submenu(i3d, "Export"), nullptr);
    bool png_top = false;
    for (const auto& it : i3d)
        png_top = png_top || it.command_id == "file.export_png";
    EXPECT_TRUE(png_top);
}

// Smoke test of the QA round 2 batch: opened on a series, the menu listed the
// series items above the whole subplot menu (~40 rows, taller than a 900 px
// window) and Show Spectrum / Show Spectrogram twice.  The subplot's items now
// sit in one submenu named after the subplot; the selection items stay.
TEST(AxesContextMenu, OnASeriesTheSubplotItemsFoldIntoOneSubmenu)
{
    CommandRegistry reg;
    register_menu_commands(reg);
    reg.register_command("view.back", "Previous View", []() {}, "Alt+Left", "Test");
    reg.register_command("figure.add_subplot_below", "Add Subplot Below", []() {}, "", "Test");

    AxesContextMenuState st;
    st.has_series_clipboard = true;
    st.selected_series      = 1;
    st.spectrum_views       = true;
    st.has_multiple_axes    = true;
    const auto plain        = build_axes_context_menu(st, &reg);

    st.subplot_submenu = "Subplot 1";
    const auto items   = build_axes_context_menu(st, &reg);
    expect_well_formed_separators(items);

    // Top level: one spectrum row, the selection actions, one subplot row.
    ASSERT_EQ(items.back().kind, AxesMenuItemKind::Submenu);
    EXPECT_EQ(items.back().label, "Subplot 1");
    for (const auto& it : items)
    {
        EXPECT_NE(it.kind, AxesMenuItemKind::AxesProperties);
        EXPECT_FALSE(it.kind == AxesMenuItemKind::Command && it.command_id.rfind("view.", 0) == 0)
            << it.label;
    }
    // Everything about the spectrum is in one row, then the selection.
    EXPECT_EQ(items.front().kind, AxesMenuItemKind::Submenu);
    EXPECT_EQ(items.front().label, "Spectrum");
    EXPECT_NE(find_command(items.front().children, "data.show_spectrum"), nullptr);
    EXPECT_NE(find_command(items.front().children, "data.show_spectrogram"), nullptr);
    EXPECT_NE(find_submenu(items.front().children, "Spectrum Time Unit"), nullptr);
    EXPECT_NE(find_command(items.front().children, "data.spectrum_options"), nullptr);
    expect_well_formed_separators(items.front().children);
    EXPECT_NE(find_kind(items, AxesMenuItemKind::CopySeries), nullptr);
    EXPECT_LE(count_actions(items), 5u);

    // Everything of the subplot menu is still there, in the submenu.
    const auto& sub = items.back().children;
    expect_well_formed_separators(sub);
    EXPECT_EQ(sub.front().kind, AxesMenuItemKind::AxesProperties);
    for (const char* id :
         {"view.autofit", "view.back", "figure.add_subplot_below", "file.copy_to_clipboard"})
        EXPECT_NE(find_command(sub, id), nullptr) << id;
    EXPECT_NE(find_submenu(sub, "Y Scale"), nullptr);
    EXPECT_NE(find_submenu(sub, "Link Axes"), nullptr);
    EXPECT_NE(find_submenu(sub, "Export"), nullptr);
    EXPECT_EQ(find_kind(sub, AxesMenuItemKind::CopySeries), nullptr);

    // The plain subplot menu (no series under the click) is unchanged.
    EXPECT_EQ(find_submenu(plain, "Subplot 1"), nullptr);
    EXPECT_EQ(plain.front().kind, AxesMenuItemKind::AxesProperties);
    EXPECT_NE(find_command(plain, "data.show_spectrum"), nullptr);
}
