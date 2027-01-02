// UI shell follow-ups (issue #107): File > Exit, menu parity with and without
// the app shell, loading a workspace with no figure open, the data tooltip
// under popups, the light-theme modal scrim, status-bar pills and the
// contrast of the welcome-screen buttons.

#include <algorithm>
#include <gtest/gtest.h>

#ifdef SPECTRA_USE_IMGUI

    #include <cstdlib>
    #include <filesystem>
    #include <fstream>
    #include <memory>
    #include <spectra/axes.hpp>
    #include <spectra/axes3d.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/figure_registry.hpp>
    #include <string>
    #include <utility>
    #include <vector>

    #include "imgui.h"
    #include "imgui_internal.h"
    #include "math/data_transform.hpp"
    #include "render/backend.hpp"
    #include "render/renderer.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/app/window_ui_context_builder.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/data_sidebar/builtin_providers.hpp"
    #include "ui/docking/dock_arrange.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/imgui/nav_request.hpp"
    #include "ui/layout/layout_manager.hpp"
    #include "ui/overlay/tooltip.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/shell/app_menu_skeleton.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/shell/status_bar.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/workspace/workspace.hpp"

using namespace spectra;

namespace
{

// Menu text for a stored binding: "Ctrl+S" here, "Cmd+S" on macOS.
[[maybe_unused]] std::string shown(const char* binding)
{
    return spectra::Shortcut::from_string(binding).display_string();
}

constexpr const char* kThemes[] = {"dark", "night", "light", "high_contrast"};

// Backend that does nothing; enough to construct a Renderer / SessionRuntime.
class NullBackend : public Backend
{
   public:
    bool           init(bool) override { return true; }
    void           shutdown() override {}
    void           wait_idle() override {}
    bool           create_surface(void*) override { return true; }
    bool           create_swapchain(uint32_t, uint32_t) override { return true; }
    bool           recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool           create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }
    PipelineHandle create_pipeline(PipelineType) override { return PipelineHandle{1}; }
    BufferHandle   create_buffer(BufferUsage, size_t) override { return BufferHandle{1}; }
    void           destroy_buffer(BufferHandle) override {}
    void           upload_buffer(BufferHandle, const void*, size_t, size_t) override {}
    TextureHandle  create_texture(uint32_t, uint32_t, const uint8_t*) override
    {
        return TextureHandle{1};
    }
    void     destroy_texture(TextureHandle) override {}
    bool     begin_frame(FrameProfiler*) override { return true; }
    void     end_frame(FrameProfiler*) override {}
    void     begin_render_pass(const Color&) override {}
    void     end_render_pass() override {}
    void     bind_pipeline(PipelineHandle) override {}
    void     bind_buffer(BufferHandle, uint32_t) override {}
    void     bind_index_buffer(BufferHandle) override {}
    void     bind_texture(TextureHandle, uint32_t) override {}
    void     push_constants(const SeriesPushConstants&) override {}
    void     set_viewport(float, float, float, float) override {}
    void     set_scissor(int32_t, int32_t, uint32_t, uint32_t) override {}
    void     set_line_width(float) override {}
    void     draw(uint32_t, uint32_t) override {}
    void     draw_instanced(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void     draw_indexed(uint32_t, uint32_t, int32_t) override {}
    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 0; }
    uint32_t swapchain_height() const override { return 0; }
};

// ImGui context with a built font atlas, for drawing outside a GPU frame.
struct ImGuiScope
{
    ImGuiScope()
    {
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280.0f, 800.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
    }
    ~ImGuiScope() { ImGui::DestroyContext(); }
};

class UiShellFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_mgr_);
        theme_mgr_.ensure_initialized();
        renderer_ = std::make_unique<Renderer>(backend_, theme_mgr_);
        session_  = std::make_unique<SessionRuntime>(backend_, *renderer_, registry_);
    }

    void TearDown() override
    {
        ui_ctx_.reset();
        session_.reset();
        renderer_.reset();
        ui::ThemeManager::set_current(nullptr);
    }

    WindowUIContext& build(bool with_imgui)
    {
        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.initial_figure_id        = initial_id_;
        options.active_figure            = &active_figure_;
        options.active_figure_id         = &active_figure_id_;
        options.session                  = session_.get();
        options.create_imgui_integration = with_imgui;
        ui_ctx_                          = build_window_ui_context(options);
        return *ui_ctx_;
    }

    NullBackend                      backend_;
    ui::ThemeManager                 theme_mgr_;
    FigureRegistry                   registry_;
    std::unique_ptr<Renderer>        renderer_;
    std::unique_ptr<SessionRuntime>  session_;
    std::unique_ptr<WindowUIContext> ui_ctx_;
    Figure*                          active_figure_    = nullptr;
    FigureId                         active_figure_id_ = INVALID_FIGURE_ID;
    FigureId                         initial_id_       = INVALID_FIGURE_ID;
};

}   // namespace

// ─── File > Exit ─────────────────────────────────────────────────────────────

TEST_F(UiShellFixture, AppQuitStopsTheSession)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    fig->subplot(1, 1, 1);
    initial_id_ = registry_.register_figure(std::move(fig));

    auto& ui = build(false);
    ASSERT_NE(ui.cmd_registry.find("app.quit"), nullptr);
    EXPECT_EQ(ui.shortcut_mgr.command_for_shortcut(Shortcut::from_string("Ctrl+Q")), "app.quit");

    ASSERT_FALSE(session_->should_exit());
    EXPECT_TRUE(ui.cmd_registry.execute("app.quit"));
    EXPECT_TRUE(session_->should_exit());
}

TEST_F(UiShellFixture, AppCancelDoesNotStopTheSession)
{
    auto& ui = build(false);
    EXPECT_TRUE(ui.cmd_registry.execute("app.cancel"));
    EXPECT_FALSE(session_->should_exit());
}

// ─── Menus: app shell and the no-shell fallback share one model ──────────────

namespace
{
const ui::shell::MenuAction* find_item(const ui::shell::MenuBar& bar,
                                       std::string_view          menu,
                                       std::string_view          label)
{
    auto& m = const_cast<ui::shell::MenuBar&>(bar).menu(menu);
    for (const auto& item : m.items())
        if (item.label == label)
            return &item;
    return nullptr;
}
}   // namespace

TEST_F(UiShellFixture, ShellFileExitRunsAppQuit)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();

    const auto* exit_item = find_item(ui.app_shell->menu_bar(), "File", "Exit");
    ASSERT_NE(exit_item, nullptr);
    EXPECT_EQ(exit_item->command_id, "app.quit");
    EXPECT_EQ(ui.app_shell->menu_bar().shortcut_resolver()("app.quit"), shown("Ctrl+Q"));

    ASSERT_TRUE(exit_item->on_click);
    exit_item->on_click();
    EXPECT_TRUE(session_->should_exit());
}

TEST_F(UiShellFixture, FallbackMenusMatchAppShellMenus)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ui.app_shell->ensure_initialized();

    ui::shell::MenuBar& shell_bar    = ui.app_shell->menu_bar();
    ui::shell::MenuBar& fallback_bar = ui.imgui_ui->fallback_menu_bar();

    EXPECT_EQ(fallback_bar.menu_names(), shell_bar.menu_names());
    for (const std::string& name : shell_bar.menu_names())
    {
        SCOPED_TRACE(name);
        const auto shell_items = ui::shell::to_imgui_menu_items(shell_bar.menu(name).items(),
                                                                shell_bar.shortcut_resolver());
        const auto fallback_items =
            ui::shell::to_imgui_menu_items(fallback_bar.menu(name).items(),
                                           fallback_bar.shortcut_resolver());
        ASSERT_EQ(fallback_items.size(), shell_items.size());
        for (size_t i = 0; i < shell_items.size(); ++i)
        {
            SCOPED_TRACE(shell_items[i].label);
            EXPECT_EQ(fallback_items[i].label, shell_items[i].label);
            EXPECT_EQ(fallback_items[i].shortcut, shell_items[i].shortcut);
            EXPECT_EQ(fallback_items[i].icon, shell_items[i].icon);
            EXPECT_EQ(static_cast<bool>(fallback_items[i].callback),
                      static_cast<bool>(shell_items[i].callback));
            EXPECT_EQ(static_cast<bool>(fallback_items[i].checked),
                      static_cast<bool>(shell_items[i].checked));
        }
    }

    // The old fallback ran "app.cancel" for Exit.
    const auto* exit_item = find_item(fallback_bar, "File", "Exit");
    ASSERT_NE(exit_item, nullptr);
    EXPECT_EQ(exit_item->command_id, "app.quit");
}

// S7-39: Spectra, spectra-px4 and spectra-ros share one menu skeleton (File,
// Edit, View, Plot, the app's own menus, Tools, Help).  Spectra had no Help
// menu, and drew Axes and Transforms after Tools.
TEST_F(UiShellFixture, MenuBarFollowsTheSharedSkeleton)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ui.app_shell->ensure_initialized();

    const std::vector<std::string> expected =
        {"File", "Edit", "View", "Plot", "Axes", "Transforms", "Tools", "Help"};
    EXPECT_EQ(ui::shell::app_menu_order({"Axes", "Transforms"}), expected);
    EXPECT_EQ(ui.app_shell->menu_bar().menu_names(), expected);
    EXPECT_EQ(ui.imgui_ui->fallback_menu_bar().menu_names(), expected);

    // Axes and Transforms are built each frame from the figure's state.
    for (const char* name : {"Axes", "Transforms"})
    {
        SCOPED_TRACE(name);
        const auto& source = ui.app_shell->menu_bar().menu(name).item_source();
        ASSERT_TRUE(source);
        EXPECT_FALSE(source().empty());
    }

    const std::pair<const char*, const char*> help_items[] = {
        {"Keyboard Shortcuts and Mouse Gestures", "help.shortcuts"},
        {"Online Documentation", "help.show"},
        {"Check for Updates", "help.check_updates"},
        {"About Spectra", "help.about"},
    };
    for (const auto& [label, id] : help_items)
    {
        SCOPED_TRACE(label);
        const auto* item = find_item(ui.app_shell->menu_bar(), "Help", label);
        ASSERT_NE(item, nullptr);
        EXPECT_EQ(item->command_id, id);
        EXPECT_NE(ui.cmd_registry.find(id), nullptr);
    }

    ASSERT_FALSE(ui.imgui_ui->is_about_open());
    EXPECT_TRUE(ui.cmd_registry.execute("help.about"));
    EXPECT_TRUE(ui.imgui_ui->is_about_open());
    EXPECT_EQ(ui.imgui_ui->about_app_name(), "Spectra");
}

// A menu entry that switches something shows whether it is on, and one that
// is greyed out says why.
TEST_F(UiShellFixture, MenuEntriesShowTheirStateAndWhyTheyAreGrey)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    fig->subplot(1, 1, 1).line(std::vector<float>{1.0f, 2.0f}, std::vector<float>{1.0f, 2.0f});
    initial_id_       = registry_.register_figure(std::move(fig));
    active_figure_id_ = initial_id_;
    active_figure_    = registry_.get(initial_id_);
    auto& ui          = build(true);
    ui.app_shell->ensure_initialized();

    const auto item = [&ui](const char* menu, const char* label)
    {
        auto&      m = ui.app_shell->menu_bar().menu(menu);
        const auto rows =
            m.item_source() ? m.item_source()() : ui::shell::to_imgui_menu_items(m.items(), {});
        for (const auto& row : rows)
            if (row.label == label)
                return row;
        ADD_FAILURE() << "no " << menu << " > " << label;
        return ImGuiIntegration::MenuItem("");
    };
    const std::pair<const char*, const char*> switches[] = {{"View", "Grid"},
                                                            {"View", "Legend"},
                                                            {"View", "Crosshair"},
                                                            {"View", "Compare at X"},
                                                            {"View", "Fullscreen Canvas"},
                                                            {"Axes", "X Axis as Date/Time"},
                                                            {"Axes", "Log Scale (X Axis)"},
                                                            {"Axes", "Log Scale (Y Axis)"}};
    for (const auto& [menu, label] : switches)
    {
        SCOPED_TRACE(label);
        const auto before = item(menu, label);
        ASSERT_TRUE(before.checked);
        ASSERT_TRUE(before.callback);
        const bool was = before.checked();
        before.callback();
        EXPECT_NE(item(menu, label).checked(), was);
    }

    const std::pair<const char*, const char*> grey[] = {{"Cut Series", "No series is selected"},
                                                        {"Copy Series", "No series is selected"},
                                                        {"Paste Series", "No series was copied"},
                                                        {"Delete Series", "No series is selected"},
                                                        {"Redo", "Nothing to redo"}};
    for (const auto& [label, why] : grey)
    {
        SCOPED_TRACE(label);
        const auto row = item("Edit", label);
        EXPECT_FALSE(row.callback);
        ASSERT_TRUE(row.tooltip);
        EXPECT_EQ(row.tooltip(), why);
    }
}

TEST_F(UiShellFixture, CorePanelListMatchesShellRegistry)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();

    const auto& entries = ui::shell::SpectraAppShell::core_panels();
    const auto  panels  = ui.app_shell->panels().all();
    ASSERT_EQ(panels.size(), entries.size());
    for (size_t i = 0; i < entries.size(); ++i)
    {
        EXPECT_EQ(panels[i]->id(), entries[i].id);
        EXPECT_EQ(panels[i]->title(), entries[i].title);
        EXPECT_EQ(panels[i]->icon(), entries[i].icon);
    }
}

// Every window built by build_window_ui_context (inproc main / detached
// windows, multiproc agent) gets a Data sidebar plot target, not only the
// first inproc window.
TEST_F(UiShellFixture, DataSidebarTargetsTheWindowsActiveFigure)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    fig->subplot(1, 1, 1);
    initial_id_ = registry_.register_figure(std::move(fig));

    auto& ui = build(true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    EXPECT_EQ(ui.imgui_ui->data_sidebar(), &ui.data_sidebar);
    const auto target = ui.data_sidebar.model().current_target();
    Figure*    active = registry_.get(initial_id_);
    ASSERT_NE(active, nullptr);
    ASSERT_NE(target.axes, nullptr);
    EXPECT_EQ(target.axes, active->axes().front().get());
    EXPECT_EQ(target.figure_id, initial_id_);
    EXPECT_EQ(target.axes_index, 0u);
}

// QA S1-19 / S1-38: opening a log from the start page shows the Data
// sidebar through the shell.  The shell's registry still held the Inspector's
// default (visible) from before the first frame and pushed it too, so the
// Inspector opened beside the sidebar and squeezed the plot.
TEST_F(UiShellFixture, ShowingOnePanelLeavesTheInspectorAsItWas)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ui.app_shell->ensure_initialized();
    LayoutManager& lm = ui.imgui_ui->get_layout_manager();
    ASSERT_FALSE(lm.is_inspector_visible()) << "the Inspector starts hidden (settings default)";

    ASSERT_TRUE(ui.app_shell->set_panel_visible("core.data", true));
    EXPECT_TRUE(lm.is_left_panel_visible());
    EXPECT_FALSE(lm.is_inspector_visible());
    EXPECT_FALSE(ui.app_shell->panel_visible("core.inspector"));

    // Toggling a panel likewise starts from what is shown.
    ASSERT_TRUE(ui.app_shell->toggle_panel("core.data"));
    EXPECT_FALSE(lm.is_left_panel_visible());
    EXPECT_FALSE(lm.is_inspector_visible());
}

TEST_F(UiShellFixture, TheDataTableIsAPanel)
{
    auto& ui = build(true);
    ui.app_shell->ensure_initialized();
    ui::TablePanel& table = ui.imgui_ui->table_panel();
    EXPECT_FALSE(table.is_visible());
    ASSERT_TRUE(ui.cmd_registry.execute("panel.toggle_table"));
    EXPECT_TRUE(table.is_visible());
    EXPECT_TRUE(ui.app_shell->panel_visible("core.table"));
    ASSERT_TRUE(ui.cmd_registry.execute("panel.toggle_table"));
    EXPECT_FALSE(table.is_visible());

    // Ctrl+G opens it, and does not close it when it is open.
    table.show_file("flight.csv");
    EXPECT_EQ(ui.shortcut_mgr.command_for_shortcut(Shortcut::from_string("Ctrl+G")), "table.go_to");
    ASSERT_TRUE(ui.cmd_registry.execute("table.go_to"));
    EXPECT_TRUE(table.is_visible());
    ASSERT_TRUE(ui.cmd_registry.execute("table.go_to"));
    EXPECT_TRUE(table.is_visible());
}

// A log's fields are listed in one place: the Data sidebar, or the Log Browser
// when that is on screen.
TEST_F(UiShellFixture, OpeningALogShowsOneBrowser)
{
    auto& ui = build(true);
    ui.app_shell->ensure_initialized();
    LayoutManager&    lm   = ui.imgui_ui->get_layout_manager();
    const std::string path = std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";

    ASSERT_TRUE(ui.app_shell->set_panel_visible("core.logs", true));
    ASSERT_TRUE(ui.imgui_ui->open_log_file(path));
    EXPECT_TRUE(ui.log_browser_panel.is_visible());
    EXPECT_FALSE(lm.is_left_panel_visible());

    ASSERT_TRUE(ui.app_shell->set_panel_visible("core.logs", false));
    ASSERT_TRUE(ui.imgui_ui->open_log_file(path));
    EXPECT_FALSE(ui.log_browser_panel.is_visible());
    EXPECT_TRUE(lm.is_left_panel_visible());
}

// A log that cannot be read changes no panel; one that is read in part says so
// although the Log Browser is closed.
TEST_F(UiShellFixture, ABadLogIsReportedWithoutOpeningAPanel)
{
    auto& ui = build(true);
    ui.app_shell->ensure_initialized();
    LayoutManager& lm = ui.imgui_ui->get_layout_manager();

    std::ifstream in(std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg",
                     std::ios::binary);
    std::string   bytes((std::istreambuf_iterator<char>(in)), {});
    ASSERT_GT(bytes.size(), 1000u);
    const auto write = [](const char* name, const std::string& text)
    {
        const std::string path = (std::filesystem::temp_directory_path() / name).string();
        std::ofstream(path, std::ios::binary) << text;
        return path;
    };
    const std::string shorter = write("spectra_shell_short.ulg", bytes.substr(0, 10));
    EXPECT_FALSE(ui.imgui_ui->open_log_file(shorter));
    EXPECT_FALSE(lm.is_left_panel_visible());
    EXPECT_FALSE(ui.log_browser_panel.is_visible());
    EXPECT_EQ(ui.log_browser_panel.status(), "ULog: the file is too small to be a ULog");
    EXPECT_TRUE(ui.toasts.toasts().empty()) << "the caller reports it";

    bytes.replace(bytes.size() - 300, 60, 60, '\xff');
    const std::string damaged = write("spectra_shell_damaged.ulg", bytes);
    ASSERT_TRUE(ui.imgui_ui->open_log_file(damaged));
    EXPECT_TRUE(lm.is_left_panel_visible());
    ASSERT_EQ(ui.toasts.toasts().size(), 1u);
    const auto& toast = ui.toasts.toasts().front();
    EXPECT_EQ(toast.kind, ui::ToastKind::Warning);
    EXPECT_EQ(toast.title, "Not all of spectra_shell_damaged.ulg could be read");
    EXPECT_NE(toast.detail.find("This log is damaged: "), std::string::npos) << toast.detail;
    std::filesystem::remove(shorter);
    std::filesystem::remove(damaged);
}

// QA S1-33 / S1-32: on the start page (no figure) Ctrl+K suggested Fit Axes,
// Toggle Grid and the like, which do nothing there, and recent files could
// not be reached from the palette.
TEST_F(UiShellFixture, StartPagePaletteSuggestsOpeningDataAndRecentFiles)
{
    auto& ui = build(true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ASSERT_TRUE(ui.fig_mgr->figure_ids().empty());
    ui::settings::SettingsStore store;
    ui.imgui_ui->set_settings_store(&store);
    const std::string recent =
        (std::filesystem::temp_directory_path() / "spectra_palette_recent.csv").string();
    store.add_recent_file(recent);

    ui.cmd_palette.open();
    ASSERT_GE(ui.cmd_palette.result_count(), 3u);
    EXPECT_EQ(ui.cmd_palette.result_id(0), "file.open");
    EXPECT_EQ(ui.cmd_palette.result_id(1), "file.recent.0");
    for (size_t i = 0; i < 6; ++i)
    {
        EXPECT_NE(ui.cmd_palette.result_id(i), "view.autofit");
        EXPECT_NE(ui.cmd_palette.result_id(i), "view.toggle_grid");
    }
    const Command* item = ui.cmd_registry.find("file.recent.0");
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->label, "Open Recent: spectra_palette_recent.csv");
    ui.cmd_palette.close();

    // A shorter list next time drops the stale item.
    store.clear_recent_files();
    ui.cmd_palette.open();
    EXPECT_EQ(ui.cmd_registry.find("file.recent.0"), nullptr);
    ui.cmd_palette.close();
    ui.imgui_ui->set_settings_store(nullptr);
}

// The submenu is made only when the recent files change: it must be there from
// the first frame, stay, and follow the list.
TEST_F(UiShellFixture, OpenRecentFollowsTheRecentFiles)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui::settings::SettingsStore store;
    const std::string           dir = std::filesystem::temp_directory_path().string();
    store.add_recent_file(dir + "/first_recent.csv");
    ui.imgui_ui->set_settings_store(&store);
    const auto labels = [&]()
    {
        ui.app_shell->sync_before_frame();
        std::vector<std::string> out;
        const auto*              recent = find_item(ui.app_shell->menu_bar(),
                                       "File",
                                       ui::shell::SpectraAppShell::RECENT_LAYOUTS_MENU);
        if (recent)
            for (const auto& item : recent->submenu)
                out.push_back(item.label);
        return out;
    };
    for (int frame = 0; frame < 3; ++frame)
    {
        const auto now = labels();
        ASSERT_FALSE(now.empty());
        EXPECT_EQ(now[0], "first_recent.csv");
    }
    store.add_recent_file(dir + "/second_recent.csv");
    auto now = labels();
    ASSERT_GE(now.size(), 2u);
    EXPECT_EQ(now[0], "second_recent.csv");
    EXPECT_EQ(now[1], "first_recent.csv");
    store.clear_recent_files();
    now = labels();
    ASSERT_EQ(now.size(), 1u);
    EXPECT_EQ(now[0], "No Recent Files");
    ui.imgui_ui->set_settings_store(nullptr);
}

TEST_F(UiShellFixture, FallbackPanelItemsTrackPanelState)
{
    auto& ui = build(true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ui::shell::MenuBar& bar = ui.imgui_ui->fallback_menu_bar();

    const ui::shell::MenuAction* panels = find_item(bar, "View", "Panels");
    ASSERT_NE(panels, nullptr);
    const ui::shell::MenuAction* plugins = nullptr;
    for (const auto& item : panels->submenu)
        if (item.label == "Plugins")
            plugins = &item;
    ASSERT_NE(plugins, nullptr);
    ASSERT_TRUE(plugins->checked);
    EXPECT_EQ(plugins->command_id, "panel.toggle_plugins");
    // Without a shell the checkmark reads ImGuiIntegration's own panel flag.
    EXPECT_FALSE(plugins->checked());
    ui.imgui_ui->set_plugins_panel_visible(true);
    EXPECT_TRUE(plugins->checked());
}

// QA S2-10: Edit holds the series clipboard next to Undo / Redo, greyed out
// while nothing is selected.
TEST_F(UiShellFixture, EditMenuHasSeriesClipboardItems)
{
    auto    fig     = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    auto&   ax      = fig->subplot(1, 1, 1);
    auto&   line    = ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    Figure* fig_ptr = fig.get();
    initial_id_     = registry_.register_figure(std::move(fig));

    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();
    const ui::shell::MenuBar& bar = ui.app_shell->menu_bar();

    const struct
    {
        const char* label;
        const char* command;
    } items[] = {{"Cut Series", "series.cut"},
                 {"Copy Series", "series.copy"},
                 {"Paste Series", "series.paste"},
                 {"Delete Series", "series.delete"}};
    for (const auto& want : items)
    {
        SCOPED_TRACE(want.label);
        ASSERT_NE(ui.cmd_registry.find(want.command), nullptr);
        const auto* item = find_item(bar, "Edit", want.label);
        ASSERT_NE(item, nullptr);
        EXPECT_EQ(item->command_id, want.command);
        ASSERT_TRUE(item->enabled);
        EXPECT_FALSE(item->enabled());   // nothing selected, nothing copied
    }
    // Undo / Redo stay first.
    auto& edit = const_cast<ui::shell::MenuBar&>(bar).menu("Edit");
    ASSERT_GE(edit.items().size(), 2u);
    EXPECT_EQ(edit.items()[0].command_id, "edit.undo");
    EXPECT_EQ(edit.items()[1].command_id, "edit.redo");

    ui.imgui_ui->select_series(fig_ptr, &ax, 0, &line, 0);
    EXPECT_TRUE(find_item(bar, "Edit", "Cut Series")->enabled());
    EXPECT_TRUE(find_item(bar, "Edit", "Copy Series")->enabled());
    EXPECT_TRUE(find_item(bar, "Edit", "Delete Series")->enabled());
    // No series clipboard content: still nothing to paste.
    EXPECT_FALSE(find_item(bar, "Edit", "Paste Series")->enabled());
}

// QA S2-22: New Window and Move Figure to Window are in the menu bar, and the
// colour vision choices are one cascading row.
TEST_F(UiShellFixture, WindowCommandsAreInTheMenuBar)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();
    const ui::shell::MenuBar& bar = ui.app_shell->menu_bar();

    const bool  has_windows = ui.cmd_registry.find("app.new_window") != nullptr;
    const auto* new_window  = find_item(bar, "File", "New Window");
    EXPECT_EQ(new_window != nullptr, has_windows);
    if (new_window)
    {
        EXPECT_EQ(new_window->command_id, "app.new_window");
    }
    const auto* move = find_item(bar, "View", "Move Figure to Window");
    EXPECT_EQ(move != nullptr, ui.cmd_registry.find("figure.move_to_window") != nullptr);
    if (move)
    {
        EXPECT_EQ(move->command_id, "figure.move_to_window");
    }

    const auto* cvd = find_item(bar, "View", "Color Vision Preview");
    ASSERT_NE(cvd, nullptr);
    EXPECT_TRUE(cvd->cascade);
    EXPECT_EQ(cvd->submenu.size(), 5u);
}

// QA S3-20 / S3-33: the panels are one cascading "Panels" row of View, and
// 3D Spike Lines is greyed out and unchecked without 3D axes.
TEST_F(UiShellFixture, ViewMenuPanelsCascadeAndSpikeLinesNeed3D)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    fig->subplot(1, 1, 1);
    initial_id_ = registry_.register_figure(std::move(fig));

    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();
    ui.app_shell->sync_before_frame();
    const ui::shell::MenuBar& bar = ui.app_shell->menu_bar();

    const auto* panels = find_item(bar, "View", "Panels");
    ASSERT_NE(panels, nullptr);
    EXPECT_TRUE(panels->cascade);
    EXPECT_FALSE(panels->submenu.empty());

    const auto* view3d = find_item(bar, "View", "3D View");
    ASSERT_NE(view3d, nullptr);
    const auto spikes =
        std::ranges::find(view3d->submenu, "3D Spike Lines", &ui::shell::MenuAction::label);
    ASSERT_NE(spikes, view3d->submenu.end());
    ASSERT_NE(ui.imgui_ui->data_interaction(), nullptr);
    ui.imgui_ui->data_interaction()->set_spikes3d(true);
    ASSERT_TRUE(spikes->enabled);
    ASSERT_TRUE(spikes->checked);
    EXPECT_FALSE(spikes->enabled());
    EXPECT_FALSE(spikes->checked());
}

// QA S3-20: the View menu is no longer than a laptop screen is high.
TEST_F(UiShellFixture, TheViewMenuFitsOnALowScreen)
{
    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ui.app_shell->ensure_initialized();
    ui.app_shell->sync_before_frame();
    auto& view = const_cast<ui::shell::MenuBar&>(ui.app_shell->menu_bar()).menu("View");

    size_t rows = 0;
    for (const auto& item : view.items())
        rows += item.separator ? 0 : 1;
    EXPECT_LE(rows, 27u);   // of 28 px, with the separators under 800 px
}

// QA S2-20 / S6-21: F hides the side panels and the nav rail (it never opens
// the inspector), shows only the active pane of a split canvas, F again puts
// everything back, and neither press goes on the undo stack.
TEST_F(UiShellFixture, FullscreenMaximizesThePaneAndRestoresTheLayout)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    fig->subplot(1, 1, 1);
    initial_id_ = registry_.register_figure(std::move(fig));

    auto& ui = build(true);
    ASSERT_NE(ui.app_shell, nullptr);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ui.app_shell->ensure_initialized();
    auto& shell = *ui.app_shell;

    // Default layout: no side panel open.
    shell.set_panel_visible("core.inspector", false);
    ASSERT_FALSE(shell.panel_visible("core.inspector"));
    ASSERT_TRUE(ui.imgui_ui->is_nav_rail_visible());
    const size_t undo_before = ui.undo_mgr.undo_count();

    ASSERT_TRUE(ui.cmd_registry.execute("view.fullscreen"));
    EXPECT_FALSE(shell.panel_visible("core.inspector"));
    EXPECT_FALSE(ui.imgui_ui->is_nav_rail_visible());
    ASSERT_TRUE(ui.cmd_registry.execute("view.fullscreen"));
    EXPECT_FALSE(shell.panel_visible("core.inspector"));
    EXPECT_TRUE(ui.imgui_ui->is_nav_rail_visible());

    // Inspector open, canvas split in two panes.
    shell.set_panel_visible("core.inspector", true);
    ASSERT_NE(ui.fig_mgr, nullptr);
    const FigureId second = ui.fig_mgr->create_figure();
    ASSERT_TRUE(dock_arrange::arrange(ui.dock_system,
                                      ui.fig_mgr->figure_ids(),
                                      dock_arrange::Mode::SideBySide,
                                      second));
    ASSERT_EQ(ui.dock_system.pane_count(), 2u);
    const auto layout = dock_arrange::capture(ui.dock_system);

    ASSERT_TRUE(ui.cmd_registry.execute("view.fullscreen"));
    EXPECT_FALSE(shell.panel_visible("core.inspector"));
    EXPECT_EQ(ui.dock_system.pane_count(), 1u);
    EXPECT_EQ(ui.dock_system.active_figure_index(), second);
    ASSERT_NE(ui.dock_system.split_view().root(), nullptr);
    EXPECT_EQ(ui.dock_system.split_view().root()->figure_count(), 2u);

    ASSERT_TRUE(ui.cmd_registry.execute("view.fullscreen"));
    EXPECT_TRUE(shell.panel_visible("core.inspector"));
    EXPECT_TRUE(ui.imgui_ui->is_nav_rail_visible());
    EXPECT_EQ(ui.dock_system.pane_count(), 2u);
    EXPECT_TRUE(dock_arrange::capture(ui.dock_system) == layout);
    EXPECT_EQ(ui.undo_mgr.undo_count(), undo_before);
}

// QA S4-23: the palette finds the property edits and the spectrum by the
// words people type.
TEST_F(UiShellFixture, PaletteFindsPropertyEditsAndSpectrum)
{
    auto& ui = build(true);
    const struct
    {
        const char* query;
        const char* first;
    } cases[] = {{"line width", "series.edit_style"},
                 {"marker", "series.edit_style"},
                 {"title", "axes.edit_properties"},
                 {"axis label", "axes.edit_properties"},
                 {"fft", "data.show_spectrum"},
                 {"derivative", "transform.derivative"},
                 {"low pass", "transform.low_pass"},
                 {"notch", "transform.band_stop"}};
    for (const auto& c : cases)
    {
        SCOPED_TRACE(c.query);
        const auto results = ui.cmd_registry.search(c.query, 5);
        ASSERT_FALSE(results.empty());
        EXPECT_EQ(results.front().command->id, c.first);
    }
    // Three filters make a curve smooth.
    std::vector<std::string> smooth;
    for (const auto& r : ui.cmd_registry.search("smooth", 3))
        smooth.push_back(r.command->id);
    std::sort(smooth.begin(), smooth.end());
    EXPECT_EQ(smooth,
              (std::vector<std::string>{"transform.gaussian",
                                        "transform.low_pass",
                                        "transform.moving_average"}));
    EXPECT_GE(ui.cmd_registry.search("filter", 20).size(), 7u);
    // "label": the series label and the axis labels come first.
    const auto label = ui.cmd_registry.search("label", 5);
    ASSERT_GE(label.size(), 2u);
    std::vector<std::string> top = {label[0].command->id, label[1].command->id};
    std::sort(top.begin(), top.end());
    EXPECT_EQ(top, (std::vector<std::string>{"axes.edit_properties", "series.edit_style"}));
}

// A transform run as a command (Ctrl+K, a key, a script) does what its menu item
// does, and a formula saved while the app runs gets a command too.
TEST_F(UiShellFixture, TransformsAreCommands)
{
    auto  fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    Axes& ax  = fig->subplot(1, 1, 1);
    ax.line(std::vector<float>{0, 1, 2}, std::vector<float>{0, 1, 4});
    initial_id_ = registry_.register_figure(std::move(fig));
    auto& ui    = build(true);

    // Nothing is drawn yet, so there is no current figure.
    const Command* derivative = ui.cmd_registry.find("transform.derivative");
    ASSERT_NE(derivative, nullptr);
    EXPECT_FALSE(derivative->unavailable_reason().empty());
    EXPECT_NE(ui.cmd_registry.find("transform.combine.sum"), nullptr);
    EXPECT_NE(ui.cmd_registry.find("transform.custom_formula"), nullptr);

    TransformRegistry::instance().register_transform("palette test formula",
                                                     [](float v) { return v; });
    ui.imgui_ui->sync_transform_commands();
    EXPECT_NE(ui.cmd_registry.find("transform.custom.palette test formula"), nullptr);
    TransformRegistry::instance().unregister_transform("palette test formula");
    ui.imgui_ui->sync_transform_commands();
    EXPECT_EQ(ui.cmd_registry.find("transform.custom.palette test formula"), nullptr);
}

// Ctrl+K finds the columns of an open file, also with the Data panel closed, and
// plots into the plot that was clicked last or a new subplot; one undo step each.
TEST_F(UiShellFixture, PalettePlotsTheSignalsOfAnOpenFile)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    fig->subplot(1, 1, 1);
    initial_id_ = registry_.register_figure(std::move(fig));
    auto& ui    = build(true);
    ui.imgui_ui->get_layout_manager().set_left_panel_visible(false);

    const std::string path =
        (std::filesystem::temp_directory_path() / "spectra_palette_signals.csv").string();
    std::ofstream(path) << "t,speed_rpm,note\n0,1,a\n1,2,b\n2,3,c\n";
    ASSERT_NE(ui.data_sidebar.csv_provider()->open_file(path), 0u);

    Figure&      figure = *registry_.get(initial_id_);
    const size_t steps  = ui.undo_mgr.undo_count();

    // The palette alone, in an ImGui context of its own.
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* own    = ImGui::CreateContext();
    ImGui::SetCurrentContext(own);
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 800);
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const auto frame = [&]()
    {
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ui.cmd_palette.draw(1280, 800);
        ImGui::Render();
    };
    const auto plot = [&](bool new_subplot)
    {
        ui.cmd_palette.open();
        frame();
        frame();
        io.AddInputCharactersUTF8("speed_rpm");
        frame();
        frame();
        EXPECT_EQ(ui.cmd_palette.result_id(0), "signal:spectra_palette_signals.csv/speed_rpm");
        io.AddKeyEvent(ImGuiMod_Shift, new_subplot);
        io.AddKeyEvent(ImGuiKey_Enter, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, false);
        io.AddKeyEvent(ImGuiMod_Shift, false);
        frame();
        EXPECT_FALSE(ui.cmd_palette.is_open());
    };
    plot(false);
    ASSERT_EQ(figure.axes().size(), 1u);
    EXPECT_EQ(figure.axes()[0]->series().size(), 1u);
    EXPECT_EQ(ui.undo_mgr.undo_count(), steps + 1);
    plot(true);
    ASSERT_EQ(figure.axes().size(), 2u);
    EXPECT_EQ(figure.axes()[1]->series().size(), 1u);
    EXPECT_EQ(ui.undo_mgr.undo_count(), steps + 2);
    ImGui::DestroyContext(own);
    ImGui::SetCurrentContext(before);
    std::filesystem::remove(path);
}

// ─── file.load_workspace with no figure open ─────────────────────────────────

namespace
{
void set_env_var(const char* name, const std::string& value)
{
    #ifdef _WIN32
    _putenv_s(name, value.c_str());
    #else
    setenv(name, value.c_str(), 1);
    #endif
}

void unset_env_var(const char* name)
{
    #ifdef _WIN32
    _putenv_s(name, "");
    #else
    unsetenv(name);
    #endif
}

// Points SPECTRA_CONFIG_DIR at a private directory so Workspace::default_path()
// never touches the real user config.
struct ScopedConfigDir
{
    explicit ScopedConfigDir(const std::filesystem::path& dir)
    {
        if (const char* v = std::getenv("SPECTRA_CONFIG_DIR"))
            old_ = v;
        std::filesystem::create_directories(dir);
        set_env_var("SPECTRA_CONFIG_DIR", dir.string());
    }
    ~ScopedConfigDir()
    {
        if (old_.empty())
            unset_env_var("SPECTRA_CONFIG_DIR");
        else
            set_env_var("SPECTRA_CONFIG_DIR", old_);
    }
    std::string old_;
};

WorkspaceData two_figure_workspace()
{
    WorkspaceData data;
    data.theme_name = "";   // keep the current theme

    WorkspaceData::FigureState grid;
    grid.width            = 900;
    grid.height           = 500;
    grid.grid_rows        = 2;
    grid.grid_cols        = 1;
    grid.custom_tab_title = "Grid";
    WorkspaceData::AxisState a0;
    a0.x_min                    = 1.0f;
    a0.x_max                    = 5.0f;
    a0.y_min                    = -2.0f;
    a0.y_max                    = 3.0f;
    WorkspaceData::AxisState a1 = a0;
    a1.x_min                    = 10.0f;
    a1.x_max                    = 20.0f;
    grid.axes                   = {a0, a1};
    data.figures.push_back(grid);

    WorkspaceData::FigureState solid;
    solid.width  = 640;
    solid.height = 480;
    WorkspaceData::AxisState a3;
    a3.is_3d   = true;
    solid.axes = {a3};
    data.figures.push_back(solid);
    return data;
}
}   // namespace

TEST(WorkspaceBuildFigure, RecreatesSizeAndSubplotLayout)
{
    const WorkspaceData data = two_figure_workspace();

    auto grid = Workspace::build_figure(data.figures[0]);
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(grid->width(), 900u);
    EXPECT_EQ(grid->height(), 500u);
    EXPECT_EQ(grid->grid_rows(), 2);
    EXPECT_EQ(grid->grid_cols(), 1);
    EXPECT_EQ(grid->axes().size(), 2u);

    auto solid = Workspace::build_figure(data.figures[1]);
    ASSERT_NE(solid, nullptr);
    ASSERT_EQ(solid->all_axes().size(), 1u);
    EXPECT_NE(dynamic_cast<Axes3D*>(solid->all_axes()[0].get()), nullptr);

    // A grid too small for its axes grows so every axes gets a slot.
    WorkspaceData::FigureState cramped = data.figures[0];
    cramped.grid_rows                  = 1;
    auto grown                         = Workspace::build_figure(cramped);
    EXPECT_EQ(grown->axes().size(), 2u);
}

TEST_F(UiShellFixture, LoadWorkspaceWithNoFigureCreatesFigures)
{
    const auto      dir = std::filesystem::temp_directory_path() / "spectra_ui_shell_ws_config";
    ScopedConfigDir scoped(dir);
    ImGuiScope      imgui;   // theme application touches ImGui style
    const auto      data = two_figure_workspace();
    ASSERT_TRUE(Workspace::save(Workspace::default_path(), data));

    auto& ui = build(false);
    ASSERT_NE(ui.fig_mgr, nullptr);
    ASSERT_EQ(ui.fig_mgr->count(), 0u);

    EXPECT_TRUE(ui.cmd_registry.execute("file.load_workspace"));

    ASSERT_EQ(ui.fig_mgr->count(), 2u);
    Figure* first = registry_.get(ui.fig_mgr->figure_ids()[0]);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->width(), 900u);
    ASSERT_EQ(first->axes().size(), 2u);
    EXPECT_FLOAT_EQ(first->axes()[0]->x_limits().min, 1.0f);
    EXPECT_FLOAT_EQ(first->axes()[1]->x_limits().max, 20.0f);
    EXPECT_EQ(ui.fig_mgr->get_title(ui.fig_mgr->figure_ids()[0]), "Grid");

    Figure* second = registry_.get(ui.fig_mgr->figure_ids()[1]);
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(second->all_axes().size(), 1u);
    EXPECT_NE(dynamic_cast<Axes3D*>(second->all_axes()[0].get()), nullptr);

    std::filesystem::remove_all(dir);
}

// ─── Nav rail tooltips ───────────────────────────────────────────────────────

// QA S4-37: rail buttons whose tooltip was just their label (Inspector,
// Plugins, Log Browser, Settings: no key bound) showed no tooltip at all.
TEST_F(UiShellFixture, RailButtonWithoutAKeyStillHasATooltip)
{
    auto& ui = build(true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ImGuiScope imgui;
    ImGuiIO&   io = ImGui::GetIO();
    ImVec2     lo, hi;
    bool       tip_shown = false;
    for (int i = 0; i < 30; ++i)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(80, 600));
        ImGui::Begin("rail_test", nullptr, ImGuiWindowFlags_NoDecoration);
        ui.imgui_ui->icon_label_button_rail("I",
                                            "Inspector",
                                            false,
                                            nullptr,
                                            nullptr,
                                            72.0f,
                                            1.0f,
                                            "Inspector");
        lo = ImGui::GetItemRectMin();
        hi = ImGui::GetItemRectMax();
        ImGui::End();
        const ImGuiWindow* tip = ImGui::FindWindowByName("##Tooltip_00");
        tip_shown |= tip && tip->Active;
        ImGui::Render();
        io.AddMousePosEvent((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    }
    EXPECT_TRUE(tip_shown);
}

// ─── Data tooltip hides while a popup is open ────────────────────────────────

TEST(UiShellTooltip, HiddenWhileAPopupIsOpen)
{
    ImGuiScope       imgui;
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();

    Axes               ax;
    std::vector<float> x = {0.0f, 1.0f};
    auto&              s = ax.line(x, x);
    s.label("signal");

    NearestPointResult nearest;
    nearest.found       = true;
    nearest.series      = &s;
    nearest.data_x      = 0.5;
    nearest.data_y      = 0.5;
    nearest.screen_x    = 400.0f;
    nearest.screen_y    = 300.0f;
    nearest.distance_px = 1.0f;

    auto draw_frame = [&](Tooltip& tip, bool popup_open) -> int
    {
        ImGui::NewFrame();
        if (popup_open)
        {
            ImGui::OpenPopup("##ctx");
            ImGui::BeginPopup("##ctx");
            ImGui::TextUnformatted("menu");
        }
        ImDrawList* dl     = ImGui::GetBackgroundDrawList();
        const int   before = dl->VtxBuffer.Size;
        tip.draw(nearest, 1280.0f, 800.0f, dl);
        const int added = dl->VtxBuffer.Size - before;
        if (popup_open)
            ImGui::EndPopup();
        ImGui::Render();
        return added;
    };

    Tooltip shown;
    shown.set_theme_manager(&tm);
    EXPECT_GT(draw_frame(shown, false), 0);

    Tooltip hidden;
    hidden.set_theme_manager(&tm);
    EXPECT_EQ(draw_frame(hidden, true), 0);
    // A tooltip that was showing hides as soon as the popup opens.
    EXPECT_EQ(draw_frame(shown, true), 0);

    ui::ThemeManager::set_current(nullptr);
}

// ─── Modal scrim ─────────────────────────────────────────────────────────────

TEST(UiShellTheme, LightModalScrimIsStrong)
{
    ImGuiScope       imgui;
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    for (const char* name : kThemes)
    {
        SCOPED_TRACE(name);
        tm.set_theme(name);
        tm.apply_to_imgui();
        const auto&     c   = tm.colors();
        const ui::Color dim = ui::modal_dim_color(c);
        const ImVec4    got = ImGui::GetStyle().Colors[ImGuiCol_ModalWindowDimBg];
        EXPECT_FLOAT_EQ(got.w, dim.a);
        if (ui::is_light_chrome(c))
        {
            EXPECT_GE(dim.a, 0.6f);
            // The scrim pulls the light chrome far down (~0.16 with the old 50% black).
            const ui::Color dimmed = dim.composite_over(c.bg_primary);
            EXPECT_LT(dimmed.luminance(), 0.11f);
            // and the dialog surface stands well apart from it.
            EXPECT_GE(c.bg_elevated.contrast_ratio(dimmed), 5.5f);
        }
        else
        {
            EXPECT_FLOAT_EQ(dim.a, 0.5f);
        }
    }
    ui::ThemeManager::set_current(nullptr);
}

// ─── Status bar ──────────────────────────────────────────────────────────────

TEST(UiShellStatusBar, PerfColorsReadOnEveryTheme)
{
    ui::ThemeManager tm;
    tm.ensure_initialized();
    for (const char* name : kThemes)
    {
        tm.set_theme(name);
        const auto& c = tm.colors();
        for (bool live : {false, true})
        {
            for (float glow : {0.0f, 0.6f})
            {
                SCOPED_TRACE(std::string(name) + (live ? " live" : " idle") + " glow "
                             + std::to_string(glow));
                const auto p = ui::status_perf_colors(c, live, glow);
                EXPECT_GE(p.fps_text.contrast_ratio(p.fps_fill), 4.5f);
                if (ui::is_light_chrome(c))
                {
                    // No dark-green badge on light chrome.
                    EXPECT_GT(p.fps_fill.luminance(), 0.5f);
                }
            }
        }
    }
}

TEST(UiShellStatusBar, ColumnsSpanTheBarAndAreNotClipped)
{
    ImGuiScope       imgui;
    ui::ThemeManager tm;
    ui::ThemeManager::set_current(&tm);
    tm.ensure_initialized();
    tm.apply_to_imgui();   // theme CellPadding has y > 0

    LayoutManager lm;
    lm.update(1280.0f, 800.0f);
    const Rect bar = lm.status_bar_rect();
    ASSERT_GT(bar.h, 0.0f);

    ImRect child_rect;
    ImRect child_clip;
    float  child_h = 0.0f;

    ui::shell::StatusBar status;
    status.set_layout_manager(&lm);
    status.add_segment({.align   = ui::shell::StatusAlign::Left,
                        .draw_fn = [&]()
                        {
                            ImGuiWindow* w = ImGui::GetCurrentWindow();
                            child_rect     = w->Rect();
                            child_clip     = w->ClipRect;
                            child_h        = ImGui::GetWindowHeight();
                            ImGui::TextUnformatted("X: 1  Y: 2");
                        }});

    ImGui::NewFrame();
    status.draw();
    ImGui::Render();

    EXPECT_FLOAT_EQ(child_rect.Min.y, bar.y);
    EXPECT_FLOAT_EQ(child_rect.Max.y, bar.y + bar.h);
    EXPECT_FLOAT_EQ(child_h, bar.h);
    // A pill (pill height + vertical pad) centred in the column fits the clip rect.
    const float pill_h =
        ui::tokens::STATUS_BAR_PILL_HEIGHT + 2.0f * ui::tokens::STATUS_BAR_PILL_PAD_V;
    const float top = child_rect.Min.y + (child_h - pill_h) * 0.5f;
    EXPECT_GE(top, child_clip.Min.y);
    EXPECT_LE(top + pill_h, child_clip.Max.y);

    ui::ThemeManager::set_current(nullptr);
}

// ─── Welcome / empty-state buttons ───────────────────────────────────────────

TEST(UiShellButtons, ActionButtonsReachContrastTargets)
{
    ui::ThemeManager tm;
    tm.ensure_initialized();
    for (const char* name : kThemes)
    {
        tm.set_theme(name);
        const auto& c = tm.colors();
        // bg_primary is what the welcome / empty-state widget draws on; bg_canvas
        // is the other supported backdrop.
        const std::pair<const char*, ui::Color> backdrops[] = {{"bg_primary", c.bg_primary},
                                                               {"bg_canvas", c.bg_canvas}};
        for (const auto& [backdrop_name, backdrop] : backdrops)
        {
            const ui::Color bg = backdrop.with_alpha(1.0f);
            for (bool primary : {true, false})
            {
                SCOPED_TRACE(std::string(name) + (primary ? " primary on " : " secondary on ")
                             + backdrop_name);
                const auto b = ui::action_button_colors(c, primary, backdrop);
                const std::pair<const char*, ui::Color> states[] = {{"fill", b.fill},
                                                                    {"hover", b.hover},
                                                                    {"active", b.active}};
                for (const auto& [state, fill] : states)
                {
                    SCOPED_TRACE(state);
                    EXPECT_FLOAT_EQ(fill.a, 1.0f);
                    // Text: 4.5:1 on every state.
                    EXPECT_GE(b.text.contrast_ratio(fill), 4.5f);
                    // Primary: the fill is the edge, a graphical object: 3:1.
                    if (primary)
                    {
                        EXPECT_GE(fill.contrast_ratio(bg), 3.0f);
                    }
                }
                if (primary)
                {
                    EXPECT_EQ(b.border.a, 0.0f);
                }
                else
                {
                    // Secondary: the outline carries the edge: 4.5:1.
                    ASSERT_GT(b.border.a, 0.0f);
                    EXPECT_GE(b.border.contrast_ratio(bg), 4.5f);
                }
            }
        }
    }
}

TEST(UiShellButtons, EnsureContrastLeavesGoodPairsAlone)
{
    const ui::Color ink(0.1f, 0.1f, 0.1f, 1.0f);
    const ui::Color paper(0.95f, 0.95f, 0.95f, 1.0f);
    const ui::Color same = ui::ensure_contrast(ink, paper, 4.5f);
    EXPECT_FLOAT_EQ(same.r, ink.r);

    const ui::Color grey(0.6f, 0.6f, 0.6f, 1.0f);
    EXPECT_LT(grey.contrast_ratio(paper), 4.5f);
    EXPECT_GE(ui::ensure_contrast(grey, paper, 4.5f).contrast_ratio(paper), 4.5f);
    const ui::Color night(0.05f, 0.05f, 0.08f, 1.0f);
    EXPECT_GE(ui::ensure_contrast(grey.with_alpha(1.0f), night, 12.0f).contrast_ratio(night),
              12.0f);
}

// Plugin and adapter panels draw on the start page too, where no figure is
// open yet; core panels are left to ImGuiIntegration there.
TEST(UiShellPanels, ExtensionPanelsDrawWithoutFigure)
{
    ImGuiScope                 context;
    ImGuiIntegration           imgui;
    ui::shell::SpectraAppShell shell(&imgui);
    shell.set_current_figure(nullptr);

    int                  draws = 0;
    ui::shell::PanelInfo info;
    info.id              = "test.panel";
    info.title           = "Test";
    info.default_visible = true;
    shell.panels().add(std::make_unique<ui::shell::CallbackPanel>(info, [&](bool*) { ++draws; }));

    int core_draws = 0;
    info.id        = "core.fake";
    shell.panels().add(
        std::make_unique<ui::shell::CallbackPanel>(info, [&](bool*) { ++core_draws; }));

    ImGui::NewFrame();
    shell.draw_movable_panels();
    ImGui::EndFrame();
    EXPECT_EQ(draws, 1);
    EXPECT_EQ(core_draws, 0);
}

// Several add-ons can draw into the scene of one window.
TEST_F(UiShellFixture, SceneCallbacksRunInOrderAndRemove)
{
    ImGuiIntegration imgui;
    std::vector<int> calls;
    const auto       a = imgui.add_scene_render_callback([&](Renderer&) { calls.push_back(1); });
    const auto       b = imgui.add_scene_render_callback([&](Renderer&) { calls.push_back(2); });
    EXPECT_NE(a, b);

    auto run = [&]
    {
        calls.clear();
        imgui.for_each_scene_render_callback([&](const ImGuiIntegration::SceneRenderCallback& cb)
                                             { cb(*renderer_); });
    };
    run();
    EXPECT_EQ(calls, (std::vector<int>{1, 2}));

    EXPECT_TRUE(imgui.remove_scene_render_callback(a));
    EXPECT_FALSE(imgui.remove_scene_render_callback(a));
    run();
    EXPECT_EQ(calls, (std::vector<int>{2}));

    const auto c = imgui.add_scene_render_callback([](Renderer&) {});
    EXPECT_NE(c, a);   // ids are never reused
    EXPECT_NE(c, b);
}

// QA S1-R3: the CSV picker focuses its filter field when it appears
// (SetKeyboardFocusHere).  ImGui applies that request at the next NewFrame; in
// an idle app that was the frame of the user's next click, so the filter took
// the click and the first click on Plot in the next queued picker was lost.
// nav_request_pending() tells the frame loop to render that frame at once.
TEST(ImGuiFocusRequest, PendingUntilTheNextFrameAppliesIt)
{
    auto run = [](bool extra_frame) -> bool
    {
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(400.0f, 300.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

        char buf[32] = "";
        bool pressed = false;
        auto frame   = [&](bool focus_field)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
            ImGui::Begin("picker");
            if (focus_field)
                ImGui::SetKeyboardFocusHere();
            ImGui::InputText("##filter", buf, sizeof(buf));
            ImGui::SetCursorPos(ImVec2(20.0f, 120.0f));
            pressed |= ImGui::Button("Plot", ImVec2(100.0f, 30.0f));
            ImGui::End();
            ImGui::Render();
        };
        io.AddMousePosEvent(70.0f, 135.0f);   // over Plot
        frame(false);
        frame(false);
        frame(true);   // the next picker appears and focuses its filter
        const bool pending = spectra::ui::nav_request_pending(*ImGui::GetCurrentContext());
        if (extra_frame)
        {
            frame(false);   // what the frame loop now renders before any input
            EXPECT_FALSE(spectra::ui::nav_request_pending(*ImGui::GetCurrentContext()));
        }
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(false);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame(false);
        frame(false);
        ImGui::DestroyContext();
        EXPECT_TRUE(pending);
        return pressed;
    };
    EXPECT_FALSE(run(false)) << "the click lands in the frame that applies the focus request";
    EXPECT_TRUE(run(true));
}

// A press and a release that arrive together take two frames; the frame loop
// draws on until the second is handled.
TEST(ImGuiQueuedInput, AFastClickShowsWhatItOpens)
{
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(400.0f, 300.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
    int        due   = 0;
    bool       seen  = false;
    const auto frame = [&]()
    {
        ImGui::NewFrame();
        due = ui::frames_due_after_input(*ImGui::GetCurrentContext(), due);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right))
            ImGui::OpenPopup("menu");
        if (ImGui::BeginPopup("menu"))
        {
            ImGui::TextUnformatted("item");
            const ImGuiWindow* w = ImGui::GetCurrentWindow();
            seen                 = !w->Hidden;
            ImGui::EndPopup();
        }
        ImGui::Render();
    };
    frame();
    EXPECT_EQ(due, 0);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    frame();
    int drawn = 0;
    for (; due > 0 && drawn < 10; ++drawn)
        frame();
    EXPECT_TRUE(seen);
    EXPECT_LT(drawn, 10);   // and then it rests
    ImGui::DestroyContext();
}

// QA S2-27: with the main window in Select, a detached or new window started
// in Pan (its rail and status bar said Pan).  Windows share one tool now.
TEST_F(UiShellFixture, WindowsShareTheTool)
{
    auto cell = std::make_shared<ToolMode>(ToolMode::Pan);
    auto make = [&]()
    {
        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.initial_figure_id        = initial_id_;
        options.active_figure            = &active_figure_;
        options.active_figure_id         = &active_figure_id_;
        options.session                  = session_.get();
        options.create_imgui_integration = true;
        options.shared_tool_mode         = cell;
        return build_window_ui_context(options);
    };
    auto main_window = make();
    ASSERT_NE(main_window->imgui_ui, nullptr);
    main_window->imgui_ui->set_interaction_mode(ToolMode::Select);

    // A window opened now starts in Select.
    auto second = make();
    ASSERT_NE(second->imgui_ui, nullptr);
    EXPECT_EQ(second->imgui_ui->get_interaction_mode(), ToolMode::Select);

    // A tool picked in either window is the tool of both.
    second->imgui_ui->set_interaction_mode(ToolMode::Measure);
    EXPECT_EQ(main_window->imgui_ui->get_interaction_mode(), ToolMode::Measure);
}

// QA S2-35: clicking Data in the nav rail and leaving the pointer there left
// the "Data (Ctrl+B)" tooltip over the panel's rows.  A click dismisses the
// tooltip until the pointer leaves the button.
TEST_F(UiShellFixture, RailTooltipHidesAfterAClick)
{
    auto& ui = build(true);
    ASSERT_NE(ui.imgui_ui, nullptr);
    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGuiContext* ctx  = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io    = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    auto frame = [&](float mx, float my, bool down)
    {
        io.DeltaTime = 0.1f;
        io.AddMousePosEvent(mx, my);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(200.0f, 200.0f));
        ImGui::Begin("rail", nullptr, ImGuiWindowFlags_NoDecoration);
        ui.imgui_ui->icon_label_button_rail("",
                                            "Data",
                                            false,
                                            nullptr,
                                            nullptr,
                                            64.0f,
                                            1.0f,
                                            "Data (Ctrl+B)");
        ImGui::End();
        ImGui::Render();
        ImGuiWindow* tip = ImGui::FindWindowByName("##Tooltip_00");
        return tip != nullptr && tip->Active;
    };
    const float bx = 20.0f, by = 20.0f;   // over the button
    bool        shown = false;
    for (int i = 0; i < 10; ++i)
        shown = frame(bx, by, false);
    EXPECT_TRUE(shown) << "hovering shows the tooltip";

    frame(bx, by, true);   // click
    frame(bx, by, false);
    for (int i = 0; i < 10; ++i)
        shown = frame(bx, by, false);
    EXPECT_FALSE(shown) << "dismissed by the click while the pointer stays";

    frame(150.0f, 150.0f, false);   // leave
    for (int i = 0; i < 10; ++i)
        shown = frame(bx, by, false);
    EXPECT_TRUE(shown) << "back again after leaving and returning";

    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(prev);
}

#endif   // SPECTRA_USE_IMGUI
