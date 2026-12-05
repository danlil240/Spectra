// The ROS 2 native plugin of the main app, loaded the way the app loads it:
// from its manifest, into an executable that exports Spectra's symbols and
// links no ROS adapter code.  One RosCore per process, one set of ROS panels,
// a ROS menu and commands per window.

#include <gtest/gtest.h>

#include <dlfcn.h>
#include <spectra/figure_registry.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <rclcpp/rclcpp.hpp>
#include <string>
#include <thread>

#include "adapters/data_source_registry.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "render/backend.hpp"
#include "render/renderer.hpp"
#include "spectra/build_id.hpp"
#include "ui/app/file_open_handlers.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_host.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/app/window_ui_context_builder.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/data_sidebar/data_sidebar.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/shell/menu_bar.hpp"
#include "ui/shell/panel_registry.hpp"
#include "ui/shell/spectra_app_shell.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/native_plugin_loader.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"

using namespace spectra;

#ifndef SPECTRA_TEST_ROS_PLUGIN_DIR
    #error "SPECTRA_TEST_ROS_PLUGIN_DIR must name the directory of spectra_ros.plugin.json"
#endif
#ifndef SPECTRA_TEST_ROS_DISTRO
    #error "SPECTRA_TEST_ROS_DISTRO must name the ROS distro the plugin was built for"
#endif

namespace
{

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

class TestHost final : public NativePluginHost
{
   public:
    logs::LogReaderRegistry& log_readers() override { return log_readers_; }
    DataSourceRegistry&      data_sources() override { return data_sources_; }
    FileOpenHandlers&        file_open_handlers() override { return files_; }
    std::string              config_dir() const override { return "/tmp"; }
    std::string_view         build_id() const override { return SPECTRA_BUILD_ID; }
    void                     request_redraw(const char*) override { ++redraws; }

    std::atomic<int>        redraws{0};
    logs::LogReaderRegistry log_readers_;
    DataSourceRegistry      data_sources_;
    FileOpenHandlers        files_;
};

const std::string kPluginDir  = SPECTRA_TEST_ROS_PLUGIN_DIR;
const std::string kPluginLib  = kPluginDir + "/libspectra_ros.so";
const std::string kDistro     = SPECTRA_TEST_ROS_DISTRO;
const char* const kPanelIds[] = {"ros.topic_list",
                                 "ros.topic_echo",
                                 "ros.topic_stats",
                                 "ros.bag_info",
                                 "ros.bag_playback",
                                 "ros.log_viewer",
                                 "ros.diagnostics",
                                 "ros.node_graph",
                                 "ros.displays",
                                 "ros.scene_viewport",
                                 "ros.inspector",
                                 "ros.tf_tree",
                                 "ros.param_editor",
                                 "ros.service_caller"};

EnvLookup env_with_distro(std::string distro)
{
    return [distro = std::move(distro)](const char* name) -> const char*
    { return std::string(name) == "ROS_DISTRO" ? distro.c_str() : nullptr; };
}

bool plugin_library_loaded()
{
    void* h = dlopen(kPluginLib.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (h)
        dlclose(h);   // drops only the reference RTLD_NOLOAD took
    return h != nullptr;
}

int count_ros_commands(const std::vector<ui::shell::MenuAction>& items)
{
    int n = 0;
    for (const auto& item : items)
    {
        n += item.command_id.rfind("ros.", 0) == 0;
        n += count_ros_commands(item.submenu);
    }
    return n;
}

class RosPluginTest : public ::testing::Test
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
        if (loader_)
            loader_->shutdown();
        loader_.reset();
        for (auto& h : hosts_)
            h.reset();
        for (auto& u : ui_)
            u.reset();
        session_.reset();
        renderer_.reset();
        ui::ThemeManager::set_current(nullptr);
    }

    WindowHost& window(int i)
    {
        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.active_figure            = &active_figure_;
        options.active_figure_id         = &active_figure_id_;
        options.session                  = session_.get();
        options.create_imgui_integration = true;
        ui_[i]                           = build_window_ui_context(options);
        hosts_[i] = make_window_host(static_cast<uint32_t>(i + 1), *ui_[i], backend_);
        return *hosts_[i];
    }

    NativePluginLoader& load(const std::string& distro = kDistro)
    {
        loader_  = std::make_unique<NativePluginLoader>(host_);
        auto man = load_native_plugin_manifest(kPluginDir + "/spectra_ros.plugin.json");
        EXPECT_TRUE(man.has_value());
        if (man)
            loader_->load({*man}, env_with_distro(distro));
        return *loader_;
    }

    // What the plugin adds to one window, by kind.
    struct Items
    {
        int  panels   = 0;
        int  visible  = 0;
        bool menu     = false;
        int  menu_cmd = 0;
        int  commands = 0;
        int  scene    = 0;
        int  drops    = 0;
    };
    Items items(int i)
    {
        Items            out;
        WindowUIContext& ui = *ui_[i];
        for (const char* id : kPanelIds)
        {
            if (const auto* p = ui.app_shell->panels().find(id))
            {
                ++out.panels;
                out.visible += p->visible();
            }
        }
        out.menu = ui.app_shell->menu_bar().has_menu("ROS");
        if (out.menu)
            out.menu_cmd = count_ros_commands(ui.app_shell->menu_bar().menu("ROS").items());
        for (const char* id :
             {"ros.panel.topic_list", "ros.open_bag", "ros.open_bag_folder", "ros.close_bag"})
            out.commands += ui.cmd_registry.find(id) != nullptr;
        ui.imgui_ui->for_each_scene_render_callback([&](const auto&) { ++out.scene; });
        out.drops = static_cast<int>(ui.imgui_ui->canvas_drop_target_count());
        return out;
    }

    NullBackend                         backend_;
    ui::ThemeManager                    theme_mgr_;
    FigureRegistry                      registry_;
    std::unique_ptr<Renderer>           renderer_;
    std::unique_ptr<SessionRuntime>     session_;
    std::unique_ptr<WindowUIContext>    ui_[2];
    std::unique_ptr<WindowHost>         hosts_[2];
    Figure*                             active_figure_    = nullptr;
    FigureId                            active_figure_id_ = INVALID_FIGURE_ID;
    TestHost                            host_;
    std::unique_ptr<NativePluginLoader> loader_;
};

}   // namespace

// First in this binary: nothing has loaded the library yet.
TEST_F(RosPluginTest, OtherDistroIsRefusedWithoutDlopen)
{
    ASSERT_FALSE(plugin_library_loaded());
    NativePluginLoader& loader = load("rolling_other");
    EXPECT_EQ(loader.loaded_count(), 0u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_EQ(st[0].reason,
              "needs ROS 2 " + kDistro + ": source /opt/ros/" + kDistro + "/setup.bash");
    EXPECT_FALSE(plugin_library_loaded());
}

TEST_F(RosPluginTest, LoadsWithRosSourced)
{
    NativePluginLoader& loader = load();
    ASSERT_EQ(loader.loaded_count(), 1u) << loader.status()[0].reason;
    const auto rows = plugins_panel_native_rows(loader.status());
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0], "ROS 2 — loaded");
}

TEST_F(RosPluginTest, EveryWindowGetsPanelsMenuAndCommands)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    for (int i = 0; i < 2; ++i)
    {
        const Items it = items(i);
        EXPECT_EQ(it.panels, 14) << "window " << i;
        EXPECT_EQ(it.visible, 0) << "window " << i;
        EXPECT_TRUE(it.menu) << "window " << i;
        EXPECT_EQ(it.menu_cmd, 17) << "window " << i;
        EXPECT_EQ(it.commands, 4) << "window " << i;
        EXPECT_EQ(it.scene, 1) << "window " << i;
        EXPECT_EQ(it.drops, 1) << "window " << i;
    }
    // Each window has its own panels.
    EXPECT_NE(ui_[0]->app_shell->panels().find("ros.topic_list"),
              ui_[1]->app_shell->panels().find("ros.topic_list"));
}

TEST_F(RosPluginTest, DetachRemovesOnlyThatWindow)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));

    loader.detach_window(*hosts_[0]);
    const Items gone = items(0);
    EXPECT_EQ(gone.panels, 0);
    EXPECT_FALSE(gone.menu);
    EXPECT_EQ(gone.commands, 0);
    EXPECT_EQ(gone.scene, 0);
    EXPECT_EQ(gone.drops, 0);
    EXPECT_EQ(items(1).panels, 14);

    // The process's node keeps running for the other window.
    auto       probe    = rclcpp::Node::make_shared("ros_plugin_detach_probe");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool       found    = false;
    while (!found && std::chrono::steady_clock::now() < deadline)
    {
        const auto names = probe->get_node_names();
        found            = std::find(names.begin(), names.end(), "/spectra") != names.end();
        if (!found)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_TRUE(found);
    EXPECT_EQ(loader.status()[0].problem, "");
}

TEST_F(RosPluginTest, ShutdownIsClean)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    loader.shutdown();
    EXPECT_EQ(items(0).panels, 0);
    EXPECT_EQ(items(1).panels, 0);
    EXPECT_FALSE(items(0).menu);
    EXPECT_EQ(loader.status()[0].problem, "");
}

TEST_F(RosPluginTest, PanelCommandTogglesThePanel)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    auto& panels = ui_[0]->app_shell->panels();
    ASSERT_NE(panels.find("ros.tf_tree"), nullptr);
    EXPECT_FALSE(panels.find("ros.tf_tree")->visible());
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.panel.tf_tree"));
    EXPECT_TRUE(panels.find("ros.tf_tree")->visible());
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.panel.tf_tree"));
    EXPECT_FALSE(panels.find("ros.tf_tree")->visible());
}

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    // As the app would have it when another component started ROS: no signal
    // handlers, so Ctrl+C still ends the process.
    rclcpp::init(0, nullptr, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
    const int rc = RUN_ALL_TESTS();
    rclcpp::shutdown();
    return rc;
}
