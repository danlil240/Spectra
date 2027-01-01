// The Inspector and Settings fields that the command palette lists: every row reaches the
// field it names, and no field of the two panels is missing from the lists.

#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <functional>
    #include <imgui.h>
    #include <imgui_internal.h>
    #include <set>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/camera.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series3d.hpp>
    #include <spectra/series_image.hpp>
    #include <spectra/series_stats.hpp>
    #include <string>
    #include <string_view>
    #include <utility>
    #include <vector>

    #include "ui/commands/palette_field.hpp"
    #include "ui/commands/shortcut_config.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/imgui/field_focus.hpp"
    #include "ui/imgui/panel_focus.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/input/axes_selection.hpp"
    #include "ui/overlay/inspector.hpp"
    #include "ui/overlay/inspector_fields.hpp"
    #include "ui/settings/settings_fields.hpp"
    #include "ui/settings/settings_panel.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/theme.hpp"

using namespace spectra;
using namespace spectra::ui;

namespace
{

std::string where(const std::string& section, const std::string& label)
{
    return section + " > " + label;
}

PaletteField named(const std::string& name, const std::string& keywords = {})
{
    PaletteField f;
    f.name     = name;
    f.where    = "Inspector, Axes 1";
    f.keywords = keywords;
    return f;
}

class PaletteFields : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ctx_           = ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1000.0f, 700.0f);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        tm_.ensure_initialized();
        ThemeManager::set_current(&tm_);
        watch_fields(
            [](void* self, const FieldPlace& p)
            { static_cast<PaletteFields*>(self)->seen_.insert(where(p.section, p.label)); },
            this);
    }
    void TearDown() override
    {
        watch_fields(nullptr, nullptr);
        ThemeManager::set_current(nullptr);
        ImGui::DestroyContext(ctx_);
    }

    void frame(const std::function<void()>& draw)
    {
        // As the app does before a frame.
        update_popup_navigation(panel_keeps_keyboard(panel_keys_));
        ImGui::NewFrame();
        widgets::update_section_animations(ImGui::GetIO().DeltaTime, false);
        draw();
        ImGui::Render();
    }

    // Draws until the request is settled, and two frames more for ImGui to follow it.
    // The frame count it took, or -1.
    int settle(const std::function<void()>& draw)
    {
        for (int i = 0; i < FIELD_FOCUS_FRAMES; ++i)
        {
            frame(draw);
            if (!field_focus_pending())
            {
                panel_keys_ = ImGui::GetCurrentContext()->NavWindow
                                  ? ImGui::GetCurrentContext()->NavWindow->RootWindow->ID
                                  : 0;
                frame(draw);
                frame(draw);
                return i;
            }
        }
        return -1;
    }

    // The item with the keyboard is in view.
    static void expect_focus_in(const char* window)
    {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        ASSERT_NE(g.NavId, 0u);
        ASSERT_NE(g.NavWindow, nullptr);
        EXPECT_TRUE(std::string(g.NavWindow->RootWindow->Name).starts_with(window))
            << g.NavWindow->RootWindow->Name;
        EXPECT_TRUE(g.NavCursorVisible || g.ActiveId == g.NavId);
        const ImRect item =
            ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[g.NavLayer]);
        ImRect view = g.NavWindow->ClipRect;
        for (ImGuiWindow* w = g.NavWindow; w; w = w->ParentWindow)
        {
            view.ClipWith(w->InnerRect);
            if (w == g.NavWindow->RootWindow)
                break;
        }
        EXPECT_GE(item.Min.y, view.Min.y - 1.0f);
        EXPECT_LE(item.Max.y, view.Max.y + 1.0f);
    }

    ImGuiContext*         ctx_ = nullptr;
    ThemeManager          tm_;
    ImGuiID               panel_keys_ = 0;   // the panel with the keyboard
    std::set<std::string> seen_;             // the fields drawn since it was cleared
};

// A figure with one series, its axes and the Inspector, as the app uses them.
class InspectorFields : public PaletteFields
{
   protected:
    void SetUp() override
    {
        PaletteFields::SetUp();
        insp_.set_on_series_y_axis([](AxesBase*, Series&, bool) {});
        insp_.set_plot_as_fn([](Series&, PlotKind) {});
    }

    void draw()
    {
        ImGui::SetNextWindowPos(ImVec2(600, 0));
        ImGui::SetNextWindowSize(ImVec2(320, 400));
        ImGui::Begin("##inspector", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::BeginChild("##inspector_content", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        insp_.draw(fig_);
        ImGui::EndChild();
        ImGui::End();
    }

    void show(const PaletteField& f)
    {
        SelectionContext sel;
        switch (static_cast<InspectorTab>(f.tab))
        {
            case InspectorTab::Figure:
                sel.select_figure(&fig_);
                break;
            case InspectorTab::Axes:
                for (const AxesSlot& slot : figure_axes_slots(fig_))
                    if (slot.index == f.axes_index)
                        select_axes_slot(sel, fig_, slot);
                break;
            case InspectorTab::Series:
                for (const AxesSlot& slot : figure_axes_slots(fig_))
                    for (const auto& s : slot.base->series())
                        if (s->instance_id() == f.series_id)
                        {
                            sel.select_series(&fig_, slot.axes2d, slot.index, s.get(), 0);
                            sel.axes_base = slot.base;
                        }
                break;
        }
        insp_.set_context(sel);
    }

    // Goes to every field the lists have for the figure, each from a closed section, then
    // compares them with the fields that were drawn.
    void check_all(const std::set<std::string>& not_listed = {})
    {
        const auto fields = list_inspector_fields(fig_, {});
        for (const InspectorTab tab :
             {InspectorTab::Figure, InspectorTab::Axes, InspectorTab::Series})
        {
            std::set<std::string> listed;
            seen_.clear();
            for (const PaletteField& f : fields)
            {
                if (static_cast<InspectorTab>(f.tab) != tab)
                    continue;
                SCOPED_TRACE(f.where + ": " + f.name);
                listed.insert(where(f.section, f.label));
                show(f);
                request_field_focus({FieldPanel::Inspector, f.section, f.label});
                ASSERT_GE(settle([this] { draw(); }), 0) << "the field is not drawn";
                if (take_field_focused(FieldPanel::Inspector))
                    expect_focus_in("##inspector");
                else
                    shown_only_.insert(f.name);
            }
            for (const std::string& field : seen_)
            {
                if (!not_listed.contains(field) && !field.ends_with(" > Back to Series List"))
                {
                    EXPECT_TRUE(listed.contains(field)) << field << " is not in the palette";
                }
            }
        }
    }

    Figure                fig_;
    Inspector             insp_;
    std::set<std::string> shown_only_;   // greyed fields
};

const std::vector<float> V{0.0f, 1.0f, 2.0f, 3.0f};

// Buttons: they do something at once, and most are commands too.
const std::set<std::string> BUTTONS{
    "STYLE > Reset to Defaults",
    "AUTOSCALE > Fit Now",
    "CAMERA > Reset Camera",
    "GRID & BORDER > Reset Text Style",
    "APPEARANCE > Automatic Bins (3)",
};

std::set<std::string> with(std::set<std::string> a, const std::set<std::string>& b)
{
    a.insert(b.begin(), b.end());
    return a;
}

// Shown in the Axes tab too, for the whole figure: the palette goes to the Figure tab.
const std::set<std::string> TWICE{"LEGEND > Show Legend", "LEGEND > Position"};

}   // namespace

// ─── Search ──────────────────────────────────────────────────────────────────

TEST(PaletteFieldSearch, TheNameCountsMoreThanTheOtherWords)
{
    const std::vector<PaletteField> fields{named("Marker", "point shape"),
                                           named("Point Size", "marker"),
                                           named("X Axis Range", "limits min max")};
    EXPECT_EQ(search_palette_fields(fields, "point"), (std::vector<size_t>{1, 0}));
    EXPECT_EQ(search_palette_fields(fields, "x limits"), (std::vector<size_t>{2}));
    EXPECT_EQ(search_palette_fields(fields, "Axis RANGE"), (std::vector<size_t>{2}));
    EXPECT_TRUE(search_palette_fields(fields, "camera").empty());
    EXPECT_TRUE(search_palette_fields(fields, "").empty());
    EXPECT_TRUE(search_palette_fields(fields, "  ").empty());
}

// ─── Which fields there are ──────────────────────────────────────────────────

TEST(InspectorFieldList, FollowsWhatIsPlotted)
{
    Figure     fig;
    const auto has = [&](const std::string& name, const SelectionContext& sel = {})
    {
        const auto fields = list_inspector_fields(fig, sel);
        return std::count_if(fields.begin(),
                             fields.end(),
                             [&](const PaletteField& f) { return f.name == name; });
    };
    EXPECT_EQ(has("Figure Title"), 1);
    EXPECT_EQ(has("X Axis Range"), 0) << "no axes";

    auto& ax = fig.subplot(1, 2, 1);
    EXPECT_EQ(has("X Axis Range"), 1);
    EXPECT_EQ(has("Line Width"), 0) << "no series";
    EXPECT_EQ(has("Time Zone"), 0);
    ax.xaxis_datetime(true);
    ax.yaxis_datetime(true);
    EXPECT_EQ(has("Time Zone"), 1) << "one for both axes";

    auto& line = ax.line(V, V).label("speed");
    auto& dots = ax.scatter(V, V).label("dots");
    EXPECT_EQ(has("Line Width"), 1);
    EXPECT_EQ(has("Point Size"), 0) << "the first series is a line";

    // The selected series, also when it is hidden; its axes come with it.
    SelectionContext sel;
    sel.select_series(&fig, &ax, 0, &dots, 1);
    EXPECT_EQ(has("Point Size", sel), 1);
    EXPECT_EQ(has("Line Width", sel), 0);
    // Without a selection, the first one that shows.
    line.visible(false);
    EXPECT_EQ(has("Point Size"), 1);

    // The axes that were clicked last, then the selected ones.
    auto& box    = fig.subplot3d(1, 2, 2);
    auto  fields = list_inspector_fields(fig, {}, &box);
    EXPECT_TRUE(std::any_of(fields.begin(),
                            fields.end(),
                            [](const PaletteField& f)
                            { return f.name == "Z Axis Range" && f.axes_index == 1; }));
    SelectionContext axes;
    select_axes_slot(axes, fig, figure_axes_slots(fig)[0]);
    fields = list_inspector_fields(fig, axes, &box);
    EXPECT_TRUE(std::none_of(fields.begin(),
                             fields.end(),
                             [](const PaletteField& f) { return f.name == "Z Axis Range"; }));

    // A selection in another figure says nothing about this one.
    Figure           other;
    auto&            other_ax = other.subplot(1, 1, 1);
    SelectionContext away;
    away.select_series(&other, &other_ax, 0, &other_ax.line(V, V), 0);
    EXPECT_EQ(has("Point Size", away), 1);
}

// ─── Every row reaches its field ─────────────────────────────────────────────

TEST_F(InspectorFields, OfALineWithDatesAndARightAxis)
{
    auto& ax = fig_.subplot(1, 1, 1);
    ax.line(V, V).label("speed");
    ax.twinx().line(V, V);
    ax.xaxis_datetime(true);
    check_all(with(BUTTONS, TWICE));
    // A line without a marker has no marker size to set.
    EXPECT_EQ(shown_only_, (std::set<std::string>{"Marker Size"}));
}

TEST_F(InspectorFields, OfDatesOnTheYAxis)
{
    auto& ax = fig_.subplot(1, 1, 1);
    ax.scatter(V, V);
    ax.yaxis_datetime(true);
    check_all(with(BUTTONS, TWICE));
    EXPECT_TRUE(shown_only_.empty());
}

TEST_F(InspectorFields, OfBars)
{
    fig_.subplot(1, 1, 1).bar(V, V);
    check_all(with(BUTTONS, TWICE));
}

TEST_F(InspectorFields, OfAHistogram)
{
    fig_.subplot(1, 1, 1).histogram(V, 4);
    check_all(with(BUTTONS, TWICE));
}

TEST_F(InspectorFields, OfAStemPlot)
{
    fig_.subplot(1, 1, 1).stem(V, V);
    check_all(with(BUTTONS, TWICE));
}

TEST_F(InspectorFields, OfAnImage)
{
    fig_.subplot(1, 1, 1).imshow(V, 2, 2);
    check_all(with(BUTTONS, TWICE));
    EXPECT_TRUE(shown_only_.contains("Series Color")) << "its colours come from the colormap";
}

TEST_F(InspectorFields, OfALineIn3D)
{
    fig_.subplot3d(1, 1, 1).line3d(V, V, V);
    check_all(with(BUTTONS, TWICE));
}

TEST_F(InspectorFields, OfASurface)
{
    auto& ax = fig_.subplot3d(1, 1, 1);
    auto& s  = ax.surface(std::vector<float>{0, 1}, std::vector<float>{0, 1}, V);
    s.colormap(ColormapType::Viridis);
    s.show_edges(true);
    s.contour_projection(true);
    check_all(with(BUTTONS, TWICE));
}

TEST_F(PaletteFields, AClosedSectionOpens)
{
    bool        open  = false;
    bool        fresh = true;
    std::string text  = "1.5";
    const auto  draw  = [&]
    {
        ImGui::SetNextWindowSize(ImVec2(320, 400));
        ImGui::Begin("panel");
        const FieldPanelScope fields(FieldPanel::Inspector);
        if (widgets::section_header("X AXIS", &open) && widgets::begin_animated_section("X AXIS"))
        {
            widgets::text_field("Label", text);
            widgets::end_animated_section();
        }
        ImGui::End();
        if (std::exchange(fresh, false))
            request_field_focus({FieldPanel::Inspector, "X AXIS", "Label"});
    };
    EXPECT_GE(settle(draw), 0);
    EXPECT_TRUE(open);
    EXPECT_TRUE(take_field_focused(FieldPanel::Inspector));
    EXPECT_FALSE(take_field_focused(FieldPanel::Inspector)) << "told once";
    // A text field is ready to type in.
    EXPECT_TRUE(ImGui::GetIO().WantTextInput);

    // The same section of another panel stays as it is.
    open = false;
    request_field_focus({FieldPanel::Settings, "X AXIS", "Label"});
    frame(draw);
    EXPECT_FALSE(open);
}

TEST_F(InspectorFields, AFieldThatNeverComesIsGivenUp)
{
    fig_.subplot(1, 1, 1).line(V, V);
    request_field_focus({FieldPanel::Inspector, "X AXIS", "No such field"});
    EXPECT_TRUE(field_focus_pending());
    for (int i = 0; i <= FIELD_FOCUS_FRAMES; ++i)
        frame([this] { draw(); });
    EXPECT_FALSE(field_focus_pending());
    EXPECT_FALSE(take_field_focused(FieldPanel::Inspector));
}

// ─── Settings ────────────────────────────────────────────────────────────────

class SettingsFields : public PaletteFields
{
   protected:
    void SetUp() override
    {
        PaletteFields::SetUp();
        config_.set_shortcut_manager(&keys_);
        panel_.set_settings_store(&store_);
        panel_.set_theme_manager(&tm_);
        panel_.set_shortcut_config(&config_);
    }

    settings::SettingsStore store_;
    ShortcutManager         keys_;
    ShortcutConfig          config_;
    settings::SettingsPanel panel_;
};

TEST_F(SettingsFields, EveryRowReachesItsField)
{
    std::set<std::string> listed;
    for (const PaletteField& f : settings::list_settings_fields())
    {
        SCOPED_TRACE(f.where + ": " + f.name);
        EXPECT_EQ(f.panel, PaletteField::Panel::Settings);
        listed.insert(where(f.section, f.label));

        // From a closed panel that was left with a search.
        panel_.set_visible(false);
        frame([this] { panel_.draw(); });
        panel_.set_search_query("zoom");
        panel_.show_field(f.tab, f.section.c_str(), f.label.c_str());
        ASSERT_GE(settle([this] { panel_.draw(); }), 0) << "the field is not drawn";
        EXPECT_EQ(panel_.active_tab(), f.tab);
        EXPECT_TRUE(take_field_focused(FieldPanel::Settings));
        expect_focus_in("Settings");
    }
    for (const std::string& field : seen_)
        EXPECT_TRUE(listed.contains(field)) << field << " is not in the palette";
}

#endif   // SPECTRA_USE_IMGUI
