// C plugins (API 2.3) add panels and menu items to the host window.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ui/workspace/native_plugin_loader.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>

    #include <string>

    #include "mock_panel_counters.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_config.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/panel_registry.hpp"
    #include "ui/workspace/plugin_api.hpp"
    #include "ui/workspace/plugin_ui_registry.hpp"

    #ifdef _WIN32
        #include <windows.h>
    #else
        #include <dlfcn.h>
    #endif

    #ifndef SPECTRA_MOCK_PANEL_PLUGIN_PATH
        #define SPECTRA_MOCK_PANEL_PLUGIN_PATH ""
    #endif
    #ifndef SPECTRA_EXAMPLE_PLUGIN_PANEL_HELLO_PATH
        #define SPECTRA_EXAMPLE_PLUGIN_PANEL_HELLO_PATH ""
    #endif

using namespace spectra;
using spectra::ui::shell::MenuAction;
using spectra::ui::shell::MenuBar;
using spectra::ui::shell::Panel;
using spectra::ui::shell::PanelRegistry;

namespace
{

constexpr const char* kPlugin = "MockPanelPlugin";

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

void draw_in_frame(Panel& panel)
{
    ImGui::NewFrame();
    panel.draw();
    ImGui::EndFrame();
}

// One window's worth of host objects.
struct HostWindow
{
    CommandRegistry commands;
    PanelRegistry   panels;
    MenuBar         menus;
    ShortcutManager shortcuts;
    UndoManager     undo;
};

const MenuAction* find_label(const std::vector<MenuAction>& items, const std::string& label)
{
    for (const auto& item : items)
    {
        if (item.label == label)
            return &item;
    }
    return nullptr;
}

const MenuAction* hello_item(MenuBar& menus)
{
    if (!menus.has_menu("Mock"))
        return nullptr;
    const MenuAction* tools = find_label(menus.menu("Mock").items(), "Tools");
    return tools ? find_label(tools->submenu, "Hello") : nullptr;
}

class PluginPanels : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        if (std::string(SPECTRA_MOCK_PANEL_PLUGIN_PATH).empty())
            GTEST_SKIP() << "mock panel plugin not built";
        ui_.set_host(&a_.panels, &a_.menus, &a_.commands);
        manager_.set_command_registry(&a_.commands);
        manager_.set_shortcut_manager(&a_.shortcuts);
        manager_.set_undo_manager(&a_.undo);
        manager_.set_plugin_ui_registry(&ui_);
        ASSERT_TRUE(load_and_bind());
    }

    void TearDown() override { manager_.unload_all(); }

    bool load_and_bind()
    {
        if (!manager_.load_plugin(SPECTRA_MOCK_PANEL_PLUGIN_PATH))
            return false;
        const PluginEntry* p = manager_.find_plugin(kPlugin);
        if (!p || !p->handle)
            return false;
    #ifdef _WIN32
        auto bind = reinterpret_cast<MockPanelBindFn>(
            GetProcAddress(static_cast<HMODULE>(p->handle), "mock_panel_bind"));
    #else
        auto bind = reinterpret_cast<MockPanelBindFn>(dlsym(p->handle, "mock_panel_bind"));
    #endif
        if (!bind)
            return false;
        counters_ = MockPanelCounters{};
        bind(&counters_);
        return true;
    }

    HostWindow        a_;
    HostWindow        b_;   // the next window, when a_ closes
    PluginUiRegistry  ui_;
    PluginManager     manager_;
    MockPanelCounters counters_;
};

}   // namespace

TEST_F(PluginPanels, RegisterDrawUnload)
{
    EXPECT_EQ(counters_.panel_rc, 0);
    EXPECT_EQ(counters_.menu_rc, 0);
    EXPECT_TRUE(ui_.sync());

    Panel* panel = a_.panels.find("mock.hello");
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panel->title(), "Mock Hello");
    EXPECT_EQ(panel->category(), "Mock");
    EXPECT_EQ(panel->default_slot(), ui::shell::DockSlot::Right);
    EXPECT_TRUE(panel->visible());

    const MenuAction* item = hello_item(a_.menus);
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->command_id, "mock.hello.run");
    ASSERT_TRUE(item->on_click);
    item->on_click();
    EXPECT_EQ(counters_.command_calls, 1);

    {
        ImGuiScope scope;
        draw_in_frame(*panel);
        EXPECT_EQ(counters_.draw_calls, 1);
        EXPECT_EQ(counters_.last_context, ImGui::GetCurrentContext());
        EXPECT_EQ(counters_.last_user_data, reinterpret_cast<void*>(0x1234));

        // Unloaded: the panel is still in the registry until the next sync,
        // but it never calls into the unloaded library again.
        ASSERT_TRUE(manager_.unload_plugin(kPlugin));
        draw_in_frame(*panel);
        EXPECT_EQ(counters_.draw_calls, 1);
    }

    EXPECT_TRUE(ui_.sync());
    EXPECT_EQ(a_.panels.find("mock.hello"), nullptr);
    EXPECT_FALSE(a_.menus.has_menu("Mock"));
}

// A throwing plugin command or panel ended the app.
TEST_F(PluginPanels, ContributionsNameThePanelAndTheMenuItem)
{
    const PluginEntry* p = manager_.find_plugin(kPlugin);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(manager_.contributions(*p),
              "Adds 1 command (command palette, Ctrl+K), 1 panel (rail and View menu), "
              "1 menu item (Mock)");
}

// Settings > Shortcuts starts from the defaults at every change.
TEST(PluginShortcuts, StayWhenAnotherShortcutIsChanged)
{
    HostWindow window;
    window.shortcuts.set_command_registry(&window.commands);
    window.commands.register_command("a.builtin", "Built-in", []() {});
    window.shortcuts.bind(Shortcut::from_string("Ctrl+F8"), "a.builtin");
    window.shortcuts.snapshot_defaults();
    PluginUiRegistry ui;
    ui.set_host(&window.panels, &window.menus, &window.commands);
    PluginManager manager;
    manager.set_command_registry(&window.commands);
    manager.set_shortcut_manager(&window.shortcuts);
    manager.set_plugin_ui_registry(&ui);
    if (std::string(SPECTRA_MOCK_PANEL_PLUGIN_PATH).empty())
        GTEST_SKIP() << "mock panel plugin not built";
    ASSERT_TRUE(manager.load_plugin(SPECTRA_MOCK_PANEL_PLUGIN_PATH));
    const Shortcut key = Shortcut::from_string("Ctrl+F9");
    ASSERT_EQ(window.shortcuts.command_for_shortcut(key), "mock.hello.run");

    ShortcutConfig config;
    config.set_shortcut_manager(&window.shortcuts);
    config.set_override("a.builtin", "Ctrl+F7");
    config.apply_overrides();
    EXPECT_EQ(window.shortcuts.command_for_shortcut(key), "mock.hello.run");

    // A choice for the plugin's own command replaces its default.
    config.set_override("mock.hello.run", "Ctrl+F6");
    config.apply_overrides();
    EXPECT_EQ(window.shortcuts.command_for_shortcut(key), "");
    EXPECT_EQ(window.shortcuts.command_for_shortcut(Shortcut::from_string("Ctrl+F6")),
              "mock.hello.run");
    manager.unload_all();
}

TEST_F(PluginPanels, AThrowingPluginDoesNotEndTheApp)
{
    ui_.sync();
    Panel* panel = a_.panels.find("mock.hello");
    ASSERT_NE(panel, nullptr);
    counters_.fail = 1;
    EXPECT_TRUE(a_.commands.execute("mock.hello.run"));
    EXPECT_EQ(counters_.command_calls, 1);

    ImGuiScope scope;
    draw_in_frame(*panel);
    EXPECT_EQ(counters_.draw_calls, 1);
    draw_in_frame(*panel);   // not asked again ...
    EXPECT_EQ(counters_.draw_calls, 1);

    counters_.fail = 0;   // ... until the plugin is switched on again
    manager_.set_plugin_enabled(kPlugin, false);
    manager_.set_plugin_enabled(kPlugin, true);
    ui_.sync();
    draw_in_frame(*panel);
    EXPECT_EQ(counters_.draw_calls, 2);
}

TEST_F(PluginPanels, ImGuiVersionMismatchRefused)
{
    EXPECT_EQ(counters_.bad_imgui_rc, -2);
    ui_.sync();
    EXPECT_EQ(a_.panels.find("mock.bad"), nullptr);
}

TEST_F(PluginPanels, BadRegistrationsReturnCodes)
{
    EXPECT_EQ(counters_.duplicate_rc, -3);
    EXPECT_EQ(counters_.null_desc_rc, -1);
    EXPECT_EQ(counters_.unknown_command_rc, -4);
    EXPECT_EQ(counters_.bad_path_rc, -1);
}

TEST_F(PluginPanels, DisabledPluginPanelHidden)
{
    ui_.sync();
    Panel* panel = a_.panels.find("mock.hello");
    ASSERT_NE(panel, nullptr);

    manager_.set_plugin_enabled(kPlugin, false);
    ui_.sync();
    EXPECT_FALSE(panel->visible());
    const MenuAction* item = hello_item(a_.menus);
    ASSERT_NE(item, nullptr);
    ASSERT_TRUE(item->enabled);
    EXPECT_FALSE(item->enabled());

    ImGuiScope scope;
    panel->set_visible(true);   // e.g. the View menu
    draw_in_frame(*panel);
    EXPECT_EQ(counters_.draw_calls, 0);

    manager_.set_plugin_enabled(kPlugin, true);
    ui_.sync();
    EXPECT_TRUE(item->enabled());
    draw_in_frame(*panel);
    EXPECT_EQ(counters_.draw_calls, 1);
}

// The host window closes while another one is open: the plugin stays loaded with its state
// and works in the other window.
TEST_F(PluginPanels, MovesToTheNextWindow)
{
    ui_.sync();
    Panel* old_panel = a_.panels.find("mock.hello");
    ASSERT_NE(old_panel, nullptr);
    old_panel->set_visible(false);
    ASSERT_TRUE(a_.commands.execute("mock.hello.run"));
    EXPECT_EQ(counters_.command_calls, 1);
    EXPECT_EQ(a_.undo.undo_count(), 1u);
    a_.commands.set_enabled("mock.hello.late", false);

    manager_.move_to_window(&b_.commands, &b_.shortcuts, &b_.undo);
    ui_.set_host(&b_.panels, &b_.menus, &b_.commands);
    ui_.sync();

    EXPECT_EQ(a_.commands.count(), 0u);
    EXPECT_EQ(a_.undo.undo_count(), 0u);
    const Command* late = b_.commands.find("mock.hello.late");
    ASSERT_NE(late, nullptr);
    EXPECT_FALSE(late->enabled);
    EXPECT_EQ(b_.shortcuts.command_for_shortcut(Shortcut::from_string("Ctrl+F9")),
              "mock.hello.run");

    Panel* panel = b_.panels.find("mock.hello");
    ASSERT_NE(panel, nullptr);
    EXPECT_FALSE(panel->visible()) << "hidden in the old window";
    {
        ImGuiScope scope;
        panel->set_visible(true);
        draw_in_frame(*panel);
        EXPECT_EQ(counters_.draw_calls, 1);
        draw_in_frame(*old_panel);
        EXPECT_EQ(counters_.draw_calls, 1) << "drawn by the old window";
    }

    // Not loaded again (that resets the counters' binding), and the handles of init reach
    // the new window.
    const MenuAction* item = hello_item(b_.menus);
    ASSERT_NE(item, nullptr);
    item->on_click();
    EXPECT_EQ(counters_.command_calls, 2);
    EXPECT_TRUE(b_.commands.find("mock.hello.late")->enabled);
    EXPECT_EQ(b_.undo.undo_count(), 1u);
    EXPECT_EQ(a_.commands.count(), 0u);

    ASSERT_TRUE(manager_.unload_plugin(kPlugin));
    EXPECT_EQ(b_.commands.count(), 0u);
    EXPECT_EQ(b_.undo.undo_count(), 0u);
}

// The shipped example (examples/plugins/panel_hello.cpp).
TEST(PluginPanelsExample, PanelHelloAddsPanelAndMenuItem)
{
    const std::string path = SPECTRA_EXAMPLE_PLUGIN_PANEL_HELLO_PATH;
    if (path.empty())
        GTEST_SKIP() << "examples not built";
    HostWindow       host;
    PluginUiRegistry ui;
    PluginManager    manager;
    ui.set_host(&host.panels, &host.menus, &host.commands);
    manager.set_command_registry(&host.commands);
    manager.set_plugin_ui_registry(&ui);
    ASSERT_TRUE(manager.load_plugin(path));
    ui.sync();

    Panel* panel = host.panels.find("hello.panel");
    ASSERT_NE(panel, nullptr);
    EXPECT_EQ(panel->title(), "Hello");
    ASSERT_TRUE(host.menus.has_menu("Tools"));
    EXPECT_NE(find_label(host.menus.menu("Tools").items(), "Say Hello"), nullptr);
    {
        ImGuiScope scope;
        draw_in_frame(*panel);   // draws through the host's ImGui context
    }
    manager.unload_all();
    ui.sync();
    EXPECT_EQ(host.panels.find("hello.panel"), nullptr);
}

    #if defined(__linux__) && defined(SPECTRA_MOCK_OWN_UI_REGISTRY_PATH)
namespace
{
void noop_draw(void*, void*) {}
}   // namespace

// On Windows a C plugin runs its own copy of PluginUiRegistry::add_panel.
// Unloading that plugin must leave nothing behind that calls into its code:
// the registry releases the panel afterwards, in the host.
TEST(PluginPanelsOwnCopy, PanelAddedByUnloadedCodeIsReleasedSafely)
{
    void* lib = dlopen(SPECTRA_MOCK_OWN_UI_REGISTRY_PATH, RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(lib, nullptr) << dlerror();
    using AddFn = int (*)(PluginUiRegistry*, const SpectraPanelDesc*, const void*);
    auto add    = reinterpret_cast<AddFn>(dlsym(lib, "mock_own_add_panel"));
    ASSERT_NE(add, nullptr);

    PluginUiRegistry reg;
    SpectraPanelDesc desc{};
    desc.id            = "own.panel";
    desc.title         = "Own";
    desc.slot          = SPECTRA_DOCK_RIGHT;
    desc.imgui_version = IMGUI_VERSION_NUM;
    desc.draw          = &noop_draw;
    int owner          = 0;
    ASSERT_EQ(add(&reg, &desc, &owner), 0);
    EXPECT_EQ(reg.panel_count(), 1u);

    reg.remove_owner(&owner);
    dlclose(lib);
    ASSERT_EQ(dlopen(SPECTRA_MOCK_OWN_UI_REGISTRY_PATH, RTLD_NOW | RTLD_NOLOAD), nullptr)
        << "the library is still mapped: this test proves nothing";

    reg.sync();
    EXPECT_EQ(reg.panel_count(), 0u);
}
    #endif

#else

TEST(PluginPanels, NeedsImGui)
{
    GTEST_SKIP() << "built without ImGui";
}

#endif   // SPECTRA_USE_IMGUI

// The Plugins panel's native section: one row per manifest found.
TEST(PluginsPanel, ListsNativeStatus)
{
    std::vector<spectra::NativePluginStatus> status(2);
    status[0].name   = "ROS 2";
    status[0].path   = "/opt/spectra/plugins/ros2.plugin.json";
    status[0].reason = "needs ROS 2 jazzy: source /opt/ros/jazzy/setup.bash";
    status[1].name   = "Mock";
    status[1].loaded = true;

    const auto rows = spectra::plugins_panel_native_rows(status);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0], "ROS 2 — needs ROS 2 jazzy: source /opt/ros/jazzy/setup.bash");
    EXPECT_EQ(rows[1], "Mock — loaded");
}
