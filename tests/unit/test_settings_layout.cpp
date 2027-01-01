// Settings window sizing (audit Q04): the modal never exceeds the viewport
// work area, its tab body scrolls and the footer actions stay reachable.

#include <gtest/gtest.h>
#include <string_view>

#include "ui/settings/settings_layout.hpp"

#if defined(SPECTRA_USE_IMGUI) && __has_include(<imgui.h>)
    #define SPECTRA_TEST_IMGUI_SETTINGS 1
    #include <imgui.h>
    #include <imgui_internal.h>

    #include <string>
    #include <vector>

    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_config.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/settings/settings_panel.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/theme.hpp"
#endif

using namespace spectra::ui::settings;

// ─── Pure sizing math ────────────────────────────────────────────────────────

TEST(SettingsLayout, LargeScreenKeepsNaturalContentSize)
{
    const SettingsVec2 s = compute_settings_window_size({2560.0f, 1440.0f}, {600.0f, 610.0f}, 1.0f);
    EXPECT_FLOAT_EQ(s.x, 600.0f);
    EXPECT_FLOAT_EQ(s.y, 610.0f);
}

TEST(SettingsLayout, LargeScreenKeepsDesignCap)
{
    const SettingsVec2 s =
        compute_settings_window_size({2560.0f, 1440.0f}, {500.0f, 1300.0f}, 1.0f);
    EXPECT_FLOAT_EQ(s.y, k_settings_max_height);
}

TEST(SettingsLayout, NarrowContentGetsMinimumWidth)
{
    const SettingsVec2 s = compute_settings_window_size({1920.0f, 1080.0f}, {200.0f, 300.0f}, 1.0f);
    EXPECT_FLOAT_EQ(s.x, k_settings_min_width);
}

TEST(SettingsLayout, CapsHeightTo720WorkAreaWithMargin)
{
    const SettingsWindowLimits lim = compute_settings_window_limits({1280.0f, 720.0f}, 1.0f);
    EXPECT_FLOAT_EQ(lim.margin, k_settings_margin);
    EXPECT_FLOAT_EQ(lim.max_size.y, 720.0f - 2.0f * k_settings_margin);

    const SettingsVec2 s = compute_settings_window_size({1280.0f, 720.0f}, {440.0f, 900.0f}, 1.0f);
    EXPECT_LE(s.y, 720.0f - 2.0f * k_settings_margin);
}

TEST(SettingsLayout, SmallWindowsFitInsideWorkArea)
{
    for (const SettingsVec2 work : {SettingsVec2{640.0f, 480.0f}, SettingsVec2{320.0f, 240.0f}})
    {
        const SettingsWindowLimits lim = compute_settings_window_limits(work, 1.0f);
        const SettingsVec2         s   = compute_settings_window_size(work, {800.0f, 900.0f}, 1.0f);
        EXPECT_GT(lim.margin, 0.0f);
        EXPECT_LE(s.x + 2.0f * lim.margin, work.x + 1e-3f);
        EXPECT_LE(s.y + 2.0f * lim.margin, work.y + 1e-3f);
        // The minimum width never forces the window past the work area.
        EXPECT_LE(lim.min_size.x, lim.max_size.x);
    }
    // 320x240: the margin shrinks (5% per side) instead of eating 48px.
    const SettingsWindowLimits tiny = compute_settings_window_limits({320.0f, 240.0f}, 1.0f);
    EXPECT_FLOAT_EQ(tiny.margin, 12.0f);
    EXPECT_FLOAT_EQ(tiny.max_size.x, 296.0f);
    EXPECT_FLOAT_EQ(tiny.max_size.y, 216.0f);
}

TEST(SettingsLayout, DisplayScalingScalesDesignValuesButNotWorkArea)
{
    // 2x scale on a large screen: design min width / cap double.
    const SettingsWindowLimits big = compute_settings_window_limits({3840.0f, 2160.0f}, 2.0f);
    EXPECT_FLOAT_EQ(big.min_size.x, 2.0f * k_settings_min_width);
    EXPECT_FLOAT_EQ(big.max_size.y, 2.0f * k_settings_max_height);
    EXPECT_FLOAT_EQ(big.margin, 2.0f * k_settings_margin);

    // 2x scale on 1280x720: still bounded by the work area.
    const SettingsVec2 s =
        compute_settings_window_size({1280.0f, 720.0f}, {2000.0f, 2000.0f}, 2.0f);
    EXPECT_LE(s.x, 1280.0f);
    EXPECT_LE(s.y, 720.0f);
    EXPECT_FLOAT_EQ(s.y, 720.0f - 2.0f * 36.0f);   // margin = min(48, 5% of 720)
}

TEST(SettingsLayout, InvalidScaleAndDegenerateWorkAreaAreSafe)
{
    const SettingsWindowLimits a = compute_settings_window_limits({1280.0f, 720.0f}, 0.0f);
    EXPECT_FLOAT_EQ(a.min_size.x, k_settings_min_width);
    const SettingsWindowLimits b = compute_settings_window_limits({1280.0f, 720.0f}, -3.0f);
    EXPECT_FLOAT_EQ(b.min_size.x, k_settings_min_width);

    const SettingsWindowLimits z = compute_settings_window_limits({0.0f, 0.0f}, 1.0f);
    EXPECT_GE(z.max_size.x, 1.0f);
    EXPECT_GE(z.max_size.y, 1.0f);
    EXPECT_LE(z.min_size.x, z.max_size.x);
}

TEST(SettingsLayout, BodyHeightLeavesRoomForChrome)
{
    EXPECT_FLOAT_EQ(compute_settings_body_max_height(672.0f, 120.0f, 40.0f), 552.0f);
    // Not enough room: keep a minimum body (the window then scrolls).
    EXPECT_FLOAT_EQ(compute_settings_body_max_height(100.0f, 120.0f, 40.0f), 40.0f);
    // The minimum body never exceeds the window itself.
    EXPECT_FLOAT_EQ(compute_settings_body_max_height(30.0f, 120.0f, 40.0f), 30.0f);
}

TEST(SettingsLayout, ClampPosKeepsWindowInsideWorkArea)
{
    const SettingsVec2 wp{0.0f, 0.0f}, ws{1280.0f, 720.0f};
    // Window grew downward past the bottom edge: pulled back up.
    SettingsVec2 p = clamp_settings_window_pos({430.0f, 300.0f}, {420.0f, 600.0f}, wp, ws, 24.0f);
    EXPECT_FLOAT_EQ(p.x, 430.0f);
    EXPECT_FLOAT_EQ(p.y, 720.0f - 24.0f - 600.0f);
    // Off the top-left: pushed in.
    p = clamp_settings_window_pos({-50.0f, -10.0f}, {420.0f, 300.0f}, wp, ws, 24.0f);
    EXPECT_FLOAT_EQ(p.x, 24.0f);
    EXPECT_FLOAT_EQ(p.y, 24.0f);
    // Larger than the work area: pinned to the work origin.
    p = clamp_settings_window_pos({100.0f, 100.0f}, {2000.0f, 900.0f}, wp, ws, 24.0f);
    EXPECT_FLOAT_EQ(p.x, 0.0f);
    EXPECT_FLOAT_EQ(p.y, 0.0f);
    // Offset work area (e.g. a menu bar reserving the top).
    p = clamp_settings_window_pos({0.0f, 0.0f}, {420.0f, 300.0f}, {0.0f, 40.0f}, ws, 24.0f);
    EXPECT_FLOAT_EQ(p.y, 64.0f);
}

// ─── Live ImGui panel ────────────────────────────────────────────────────────

#ifdef SPECTRA_TEST_IMGUI_SETTINGS

namespace
{

class SettingsPanelImGui : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ctx_           = ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

        tm_.ensure_initialized();
        spectra::ui::ThemeManager::set_current(&tm_);
        shortcuts_.register_defaults();
        shortcut_cfg_.set_shortcut_manager(&shortcuts_);

        panel_.set_settings_store(&store_);
        panel_.set_theme_manager(&tm_);
        panel_.set_shortcut_config(&shortcut_cfg_);
    }

    void TearDown() override
    {
        spectra::ui::ThemeManager::set_current(nullptr);
        ImGui::DestroyContext(ctx_);
    }

    void pump(float w, float h, int frames = 8)
    {
        ImGui::GetIO().DisplaySize = ImVec2(w, h);
        for (int i = 0; i < frames; ++i)
        {
            spectra::ui::update_popup_navigation();
            ImGui::NewFrame();
            panel_.draw();
            ImGui::Render();
        }
    }

    // One press and release, in the size of the last pump().
    void press(ImGuiKey key, bool shift = false)
    {
        ImGuiIO&     io   = ImGui::GetIO();
        const ImVec2 size = io.DisplaySize;
        if (shift)
            io.AddKeyEvent(ImGuiMod_Shift, true);
        io.AddKeyEvent(key, true);
        pump(size.x, size.y, 2);
        io.AddKeyEvent(key, false);
        if (shift)
            io.AddKeyEvent(ImGuiMod_Shift, false);
        pump(size.x, size.y, 2);
    }

    // The text drawn in one frame.
    std::string text()
    {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        panel_.draw();
        std::string out = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        return out;
    }

    static ImGuiTable* shortcut_table()
    {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        for (int i = 0; i < g.Tables.GetMapSize(); ++i)
            if (ImGuiTable* t = g.Tables.TryGetMapData(i))
                if (t->LastFrameActive == g.FrameCount && t->ColumnsCount == 3)
                    return t;
        return nullptr;
    }

    static ImGuiWindow* settings_window() { return ImGui::FindWindowByName("Settings##spectra"); }

    static ImGuiWindow* body_window(ImGuiWindow* parent)
    {
        for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        {
            if (w->ParentWindow == parent && (w->Flags & ImGuiWindowFlags_ChildWindow)
                && std::string_view(w->Name).find("##settings_body") != std::string_view::npos
                && w->Active)
                return w;
        }
        return nullptr;
    }

    // Window fully on screen; the footer (drawn in the parent after the body)
    // is reachable without scrolling the window itself.
    void expect_fits(float w, float h)
    {
        ImGuiWindow* win = settings_window();
        ASSERT_NE(win, nullptr);
        EXPECT_GE(win->Pos.x, -0.5f);
        EXPECT_GE(win->Pos.y, -0.5f);
        EXPECT_LE(win->Pos.x + win->Size.x, w + 0.5f) << "width " << win->Size.x;
        EXPECT_LE(win->Pos.y + win->Size.y, h + 0.5f) << "height " << win->Size.y;
        EXPECT_LE(win->ScrollMax.y, 0.5f) << "footer pushed below the window";
    }

    ImGuiContext*             ctx_ = nullptr;
    spectra::ui::ThemeManager tm_;
    SettingsStore             store_;
    spectra::ShortcutManager  shortcuts_;
    spectra::ShortcutConfig   shortcut_cfg_;
    SettingsPanel             panel_;
};

}   // namespace

TEST_F(SettingsPanelImGui, LargeScreenAutoSizesWithoutScrolling)
{
    panel_.open();
    pump(2560.0f, 1600.0f);
    expect_fits(2560.0f, 1600.0f);

    // Appearance (theme previews, palettes, colour vision, glass) is taller
    // than the design cap: the window stops at the cap and only the body scrolls.
    ImGuiWindow* win = settings_window();
    ASSERT_NE(win, nullptr);
    EXPECT_LE(win->Size.y, k_settings_max_height + 0.5f);
    ImGuiWindow* body = body_window(win);
    ASSERT_NE(body, nullptr);
    EXPECT_GT(body->ScrollMax.y, 0.5f);

    // A short tab keeps the dialog's height (it used to jump between tabs,
    // QA 2026-12) and does not scroll.
    const float tall_h = win->Size.y;
    panel_.select_tab(2);
    pump(2560.0f, 1600.0f);
    expect_fits(2560.0f, 1600.0f);
    win = settings_window();
    ASSERT_NE(win, nullptr);
    EXPECT_NEAR(win->Size.y, tall_h, 1.0f);
    body = body_window(win);
    ASSERT_NE(body, nullptr);
    EXPECT_LE(body->ScrollMax.y, 0.5f) << "UI Defaults body should fit on a large screen";
}

TEST_F(SettingsPanelImGui, PaletteSectionSaysSeriesFollowThePalette)
{
    // A theme switch recolours auto-coloured series (S4-25): the Appearance
    // tab says so next to the palette choice.
    panel_.select_tab(0);
    panel_.open();
    pump(2560.0f, 1600.0f);
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    panel_.draw();
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::Render();
    EXPECT_NE(text.find("Series with automatic colors"), std::string::npos) << text;
}

TEST_F(SettingsPanelImGui, SearchListsMatchingSectionsAcrossTabs)
{
    panel_.open();
    panel_.set_search_query("tritanopia");
    pump(1280.0f, 900.0f);
    expect_fits(1280.0f, 900.0f);
    ImGuiWindow* win = settings_window();
    ASSERT_NE(win, nullptr);
    ImGuiWindow* body = body_window(win);
    ASSERT_NE(body, nullptr);
    EXPECT_NE(std::string_view(body->Name).find("##settings_body_search"), std::string_view::npos);

    // A tab switch leaves search mode.
    panel_.select_tab(1);
    pump(1280.0f, 900.0f);
    EXPECT_TRUE(panel_.search_query().empty());
    EXPECT_EQ(panel_.active_tab(), 1);
}

TEST_F(SettingsPanelImGui, AppearanceFitsSmallViewportsAndBodyScrolls)
{
    for (const ImVec2 sz : {ImVec2(640.0f, 480.0f), ImVec2(320.0f, 240.0f)})
    {
        SCOPED_TRACE(testing::Message() << sz.x << "x" << sz.y);
        panel_.select_tab(0);
        panel_.open();
        pump(sz.x, sz.y);
        expect_fits(sz.x, sz.y);

        ImGuiWindow* body = body_window(settings_window());
        ASSERT_NE(body, nullptr);
        EXPECT_GT(body->ScrollMax.y, 0.0f) << "appearance controls must scroll, not be cut off";
    }
}

TEST_F(SettingsPanelImGui, DisplayScaling2xAt720Fits)
{
    ImGui::GetStyle().FontScaleDpi = 2.0f;
    panel_.open();
    pump(1280.0f, 720.0f);
    expect_fits(1280.0f, 720.0f);
    ImGuiWindow* body = body_window(settings_window());
    ASSERT_NE(body, nullptr);
    EXPECT_GT(body->ScrollMax.y, 0.0f);
}

TEST_F(SettingsPanelImGui, EveryTabFits720AndSmallWindows)
{
    for (const ImVec2 sz :
         {ImVec2(1280.0f, 720.0f), ImVec2(640.0f, 480.0f), ImVec2(320.0f, 240.0f)})
    {
        for (int tab = 0; tab < 3; ++tab)
        {
            SCOPED_TRACE(testing::Message() << sz.x << "x" << sz.y << " tab " << tab);
            panel_.select_tab(tab);
            panel_.open();
            pump(sz.x, sz.y);
            expect_fits(sz.x, sz.y);
        }
    }
}

// The app renders on demand, so a capture (or the user) may see the second
// frame after opening; the window must already be at its final size then.
TEST_F(SettingsPanelImGui, SettlesOnSecondFrameAfterOpening)
{
    for (int tab = 0; tab < 3; ++tab)
    {
        SCOPED_TRACE(testing::Message() << "tab " << tab);
        panel_.set_visible(false);
        pump(1280.0f, 720.0f, 2);
        panel_.select_tab(tab);
        panel_.open();
        pump(1280.0f, 720.0f, 2);
        expect_fits(1280.0f, 720.0f);
        ImGuiWindow* win = settings_window();
        ASSERT_NE(win, nullptr);
        // No stale scrollbar on a body whose content fits.
        ImGuiWindow* body = body_window(win);
        ASSERT_NE(body, nullptr);
        EXPECT_EQ(body->ScrollbarY, body->ContentSize.y > body->Size.y + 0.5f);
        const ImVec2 early_pos = win->Pos, early_size = win->Size;
        pump(1280.0f, 720.0f, 6);
        EXPECT_FLOAT_EQ(win->Size.x, early_size.x);
        EXPECT_FLOAT_EQ(win->Size.y, early_size.y);
        EXPECT_FLOAT_EQ(win->Pos.y, early_pos.y);
    }
}

TEST_F(SettingsPanelImGui, ShrinkingViewportWhileOpenKeepsWindowOnScreen)
{
    panel_.open();
    pump(1920.0f, 1080.0f);
    pump(640.0f, 480.0f);
    expect_fits(640.0f, 480.0f);
    // The width stays at its natural value instead of latching to the maximum
    // when the height becomes constrained.
    ImGuiWindow* win = settings_window();
    ASSERT_NE(win, nullptr);
    EXPECT_FLOAT_EQ(win->Size.x, k_settings_min_width);
}

// QA S4-18: the Shortcuts tab groups commands under a category heading, shows
// their names (not "Category: Name" cut off), and every key of a command.
TEST_F(SettingsPanelImGui, ShortcutsAreGroupedAndListEveryKey)
{
    spectra::CommandRegistry reg;
    reg.register_command(
        "figure.move_to_window",
        "Move Figure to Window",
        []() {},
        "Ctrl+Shift+M",
        "App");
    reg.register_command("view.split_down", "Split Down", []() {}, "Ctrl+Shift+\\", "View");
    shortcuts_.set_command_registry(&reg);
    shortcuts_.bind(spectra::Shortcut::from_string("Ctrl+Shift+/"), "view.split_down");

    panel_.open();
    panel_.select_tab(1);
    pump(1280.0f, 900.0f);

    ImGui::GetIO().DisplaySize = ImVec2(1280.0f, 900.0f);
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    panel_.draw();
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::Render();
    shortcuts_.set_command_registry(nullptr);

    EXPECT_NE(text.find("Move Figure to Window"), std::string::npos) << text;
    EXPECT_EQ(text.find("App: "), std::string::npos) << text;
    EXPECT_EQ(text.find("View: "), std::string::npos) << text;
    // Category headings come before their rows.
    const size_t app  = text.find("App");
    const size_t move = text.find("Move Figure to Window");
    ASSERT_NE(app, std::string::npos) << text;
    EXPECT_LT(app, move);
    const std::string both = spectra::Shortcut::from_string("Ctrl+Shift+\\").display_string() + ", "
                             + spectra::Shortcut::from_string("Ctrl+Shift+/").display_string();
    EXPECT_NE(text.find(both), std::string::npos) << text;
    // No "Filter" label after the filter box (its hint says it).
    EXPECT_NE(text.find("{ Filter by"), std::string::npos) << text;
    EXPECT_EQ(text.find("} Filter"), std::string::npos) << text;
}

// Tab goes from control to control, also to the theme cards, and Space presses them.
TEST_F(SettingsPanelImGui, TabAndSpaceChooseATheme)
{
    panel_.open();
    pump(1280.0f, 900.0f);
    int cards = 0;
    for (int i = 0; i < 20 && cards < 2; ++i)
    {
        press(ImGuiKey_Tab);
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        ASSERT_NE(g.NavWindow, nullptr);
        // Nothing else in Settings is as high as a theme card.
        cards += g.NavCursorVisible && g.NavWindow->NavRectRel[0].GetHeight() > 60.0f ? 1 : 0;
    }
    ASSERT_EQ(cards, 2) << "the theme cards were not reached";
    ASSERT_EQ(tm_.current_theme_name(), "night");
    press(ImGuiKey_Space);
    EXPECT_EQ(tm_.current_theme_name(), tm_.available_themes()[1]);
}

// One Esc closes one level: the question first, then Settings.
TEST_F(SettingsPanelImGui, EscClosesTheQuestionAndNotSettings)
{
    for (const int tab : {0, 1})
    {
        SCOPED_TRACE(tab);
        panel_.select_tab(tab);
        panel_.open();
        pump(1280.0f, 900.0f);
        press(ImGuiKey_Tab, true);   // backwards from the first control: the last one, "Reset..."
        press(ImGuiKey_Space);
        ASSERT_EQ(ImGui::GetCurrentContext()->OpenPopupStack.Size, 2) << "no question";
        press(ImGuiKey_Escape);
        EXPECT_EQ(ImGui::GetCurrentContext()->OpenPopupStack.Size, 1);
        EXPECT_TRUE(panel_.is_visible());
        press(ImGuiKey_Escape);
        EXPECT_FALSE(panel_.is_visible());
        pump(1280.0f, 900.0f);
    }
}

TEST_F(SettingsPanelImGui, ResetAllSettingsKeepsOnlyWhatTheUserCollected)
{
    auto& d            = store_.data_mut();
    d.motion           = spectra::ui::settings::Motion::Reduced;
    d.ui_scale         = 1.5f;
    d.plot.line_width  = 5.0f;
    d.timeline_visible = true;
    d.recent_files     = {"/data/run.csv"};
    d.plugin_scan_dirs = {"/plugins"};
    d.fit_formulas     = {"a*x + b"};
    tm_.set_theme("light");
    tm_.set_cvd_preview(spectra::ui::CVDType::Protanopia);

    panel_.reset_all_settings();
    const spectra::ui::settings::SettingsData fresh;
    EXPECT_EQ(d.motion, fresh.motion);
    EXPECT_EQ(d.ui_scale, fresh.ui_scale);
    EXPECT_EQ(d.plot.line_width, fresh.plot.line_width);
    EXPECT_FALSE(d.timeline_visible);
    EXPECT_EQ(tm_.current_theme_name(), "night");
    EXPECT_EQ(tm_.cvd_preview(), spectra::ui::CVDType::None);
    EXPECT_EQ(d.recent_files, std::vector<std::string>{"/data/run.csv"});
    EXPECT_EQ(d.plugin_scan_dirs, std::vector<std::string>{"/plugins"});
    EXPECT_EQ(d.fit_formulas, std::vector<std::string>{"a*x + b"});
}

// A changed shortcut has a third button, "Reset", and its column has room for it.
TEST_F(SettingsPanelImGui, AChangedShortcutCanBeReset)
{
    spectra::CommandRegistry reg;
    reg.register_command("view.home", "Home", []() {}, "H", "View");
    shortcuts_.set_command_registry(&reg);
    panel_.open();
    panel_.select_tab(1);
    pump(1280.0f, 900.0f);
    EXPECT_EQ(text().find("[ Reset ]"), std::string::npos);

    shortcut_cfg_.set_override("view.home", "Ctrl+Shift+J");
    pump(1280.0f, 900.0f);
    const ImGuiTable* table = shortcut_table();
    ASSERT_NE(table, nullptr);
    const ImGuiTableColumn& actions = table->Columns[2];
    EXPECT_LE(actions.ContentMaxXUnfrozen, actions.WorkMaxX) << "a button is cut off";
    EXPECT_NE(text().find("[ Reset ]"), std::string::npos);
    shortcuts_.set_command_registry(nullptr);
}

// The options come before the shortcuts, whose table is as high as the rows found.
TEST_F(SettingsPanelImGui, SearchShowsOptionsAboveShortcuts)
{
    spectra::CommandRegistry reg;
    reg.register_command("view.toggle_legend", "Toggle Legend", []() {}, "L", "View");
    shortcuts_.set_command_registry(&reg);
    panel_.open();
    panel_.set_search_query("legend");
    pump(1280.0f, 900.0f);
    const std::string found = text();
    const size_t      plot  = found.find("Plot Defaults");
    const size_t      keys  = found.find("Toggle Legend");
    ASSERT_NE(plot, std::string::npos) << found;
    ASSERT_NE(keys, std::string::npos) << found;
    EXPECT_LT(plot, keys);
    pump(1280.0f, 900.0f, 1);
    const ImGuiTable* table = shortcut_table();
    ASSERT_NE(table, nullptr);
    EXPECT_LT(table->OuterRect.GetHeight(), 5.0f * ImGui::GetFrameHeightWithSpacing());
    shortcuts_.set_command_registry(nullptr);
}

#endif   // SPECTRA_TEST_IMGUI_SETTINGS
