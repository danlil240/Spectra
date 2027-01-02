// The ROS 2 native plugin of the main app, loaded the way the app loads it:
// from its manifest, into an executable that exports Spectra's symbols and
// links no ROS adapter code.  One RosCore per process, one set of ROS panels,
// a ROS menu and commands per window.

#include <gtest/gtest.h>

#include <dlfcn.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <unistd.h>
#include <spectra/figure_registry.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <rclcpp/rclcpp.hpp>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <std_msgs/msg/float64.hpp>
#include <string>
#include <string_view>
#include <thread>

#ifdef SPECTRA_ROSBAG2_COMPRESSION
    #include <rosbag2_compression/base_compressor_interface.hpp>
    #include <rosbag2_compression/compression_factory.hpp>
#endif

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
#include "ui/data/axis_link.hpp"
#include "ui/data_sidebar/data_sidebar.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/shell/menu_bar.hpp"
#include "ui/shell/panel_registry.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/shell/spectra_app_shell.hpp"
#include "ui/shell/status_bar.hpp"
#include "ui/theme/theme.hpp"
#include "ui/workspace/native_plugin_loader.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"
#include "ui/workspace/layout.hpp"
#include "ui/workspace/workspace.hpp"
#include "ui/native_dialog_policy.hpp"

#ifdef SPECTRA_ROS2_BAG
    #include "float64_test_bag.hpp"
    #include "slow_file.hpp"
#endif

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
    logs::LogReaderRegistry&                log_readers() override { return log_readers_; }
    DataSourceRegistry&                     data_sources() override { return data_sources_; }
    FileOpenHandlers&                       file_open_handlers() override { return files_; }
    std::string                             config_dir() const override { return "/tmp"; }
    std::optional<std::vector<std::string>> launch_args(std::string_view name) const override
    {
        return name == "ROS 2" ? args : std::nullopt;
    }
    std::string_view build_id() const override { return SPECTRA_BUILD_ID; }
    void             request_redraw(const char*) override { ++redraws; }

    // The rest of `spectra --addon "ROS 2" ...`.
    std::optional<std::vector<std::string>> args;
    std::atomic<int>                        redraws{0};
    logs::LogReaderRegistry                 log_readers_;
    DataSourceRegistry                      data_sources_;
    FileOpenHandlers                        files_;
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
                                 "ros.service_caller",
                                 "ros.live_plots",
                                 "ros.expression_editor",
                                 "ros.bag_record",
                                 "ros.record_video"};

constexpr Rect kWorkspace{48.0f, 60.0f, 1552.0f, 900.0f};

// Dear ImGui with a font, to draw panels without a GPU.
struct ImGuiScope
{
    ImGuiScope()
    {
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1600.0f, 1000.0f);
        io.DeltaTime   = 1.0f / 60.0f;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    }
    ~ImGuiScope() { ImGui::DestroyContext(); }
    ImGuiScope(const ImGuiScope&)            = delete;
    ImGuiScope& operator=(const ImGuiScope&) = delete;
};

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

// The ROS menu's item for `command_id` (null when it has none).
const ui::shell::MenuAction* find_menu_item(const std::vector<ui::shell::MenuAction>& items,
                                            const std::string&                        command_id)
{
    for (const auto& item : items)
    {
        if (item.command_id == command_id)
            return &item;
        if (const auto* sub = find_menu_item(item.submenu, command_id))
            return sub;
    }
    return nullptr;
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
        // What the plugin keeps for the user (last session, favourites) goes here.
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        config_          = std::filesystem::temp_directory_path()
                  / ("spectra_ros_plugin_" + std::to_string(::getpid())) / info->name();
        std::filesystem::create_directories(config_);
        ::setenv("SPECTRA_CONFIG_DIR", config_.c_str(), 1);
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
        std::error_code ec;
        std::filesystem::remove_all(config_, ec);
    }
    // The first line of window i's active figure.
    LineSeries* first_line(int i)
    {
        Figure* fig = ui_[i]->fig_mgr->active_figure();
        if (!fig || fig->axes().empty() || fig->axes()[0]->series().empty())
            return nullptr;
        return dynamic_cast<LineSeries*>(fig->axes_mut()[0]->series_mut()[0].get());
    }
    // What the lines of window i show, figure by figure.
    using Bindings = std::vector<std::vector<std::string>>;
    Bindings bindings(int i)
    {
        Bindings out;
        for (const FigureId id : ui_[i]->fig_mgr->figure_ids())
        {
            out.emplace_back();
            for (const auto& ax : ui_[i]->fig_mgr->get_figure(id)->axes())
                for (const auto& s : ax->series())
                    out.back().push_back(s->data_binding());
        }
        return out;
    }
    // A session with one figure per topic, each with the topic's `field`.
    std::string session_file(const std::vector<std::string>& topics,
                             const std::string&              field = "data",
                             const std::string&              bag   = {})
    {
        const auto figure = [&](const std::string& topic)
        {
            return R"("version": 3, "subplot_rows": 1, "subplot_cols": 1, "subscriptions": )"
                   R"([{"topic": ")"
                   + topic + R"(", "field_path": ")" + field + R"(", "subplot_slot": 1}])";
        };
        std::string text =
            "{" + figure(topics.at(0)) + R"(, "bag_path": ")" + bag + R"(", "more_figures": [)";
        for (size_t i = 1; i < topics.size(); ++i)
            text += (i > 1 ? ", {" : "{") + figure(topics[i]) + "}";
        const std::string path = (config_ / "test.spectra-ros-session").string();
        std::ofstream(path) << text << "]}";
        return path;
    }
    // Publishes on `topic` and passes window i until `line` has `count` samples.
    bool receives(int i, const std::string& topic, const LineSeries& line, size_t count = 3)
    {
        auto       node  = rclcpp::Node::make_shared("ros_plugin_receives_pub");
        auto       pub   = node->create_publisher<std_msgs::msg::Float64>(topic, 10);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (line.point_count() < count && std::chrono::steady_clock::now() < until)
        {
            std_msgs::msg::Float64 msg;
            msg.data = 2.0;
            pub->publish(msg);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            pass(i);
        }
        return line.point_count() >= count;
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

    // The user switched the add-on on, unless @p switched_on is false.
    NativePluginLoader& load(const std::string& distro = kDistro, bool switched_on = true)
    {
        loader_ = std::make_unique<NativePluginLoader>(host_);
        if (switched_on)
            loader_->set_enabled_names({"ROS 2"});
        auto man = load_native_plugin_manifest(kPluginDir + "/spectra_ros.plugin.json");
        EXPECT_TRUE(man.has_value());
        if (man)
            loader_->load({*man}, env_with_distro(distro));
        return *loader_;
    }

    // One pass of the app's main loop for window i.
    void pass(int i)
    {
        ui_[i]->run_background_ticks();
        ui_[i]->fig_mgr->process_pending();
    }
    // Passes until window i says that `bag` is open.
    bool opens(int i, const std::string& bag)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < until)
        {
            pass(i);
            if (hosts_[i]->data_sidebar().status() == "Opened ROS bag " + bag)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    // Plots the only field of `topic` in `ax` of window i's active figure, as a click in
    // the Data sidebar does.
    bool plot_in(int i, const std::string& topic, Axes& ax)
    {
        auto* provider = hosts_[i]->data_sidebar().find_provider("ros_topics");
        ui::data_sidebar::PlotTarget target;
        target.axes      = &ax;
        target.figure_id = ui_[i]->fig_mgr->active_index();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (provider && std::chrono::steady_clock::now() < until)
        {
            pass(i);
            std::vector<ui::data_sidebar::DataSource> sources;
            provider->list_sources(sources);
            for (const auto& s : sources)
                if (s.name == topic && s.fields.size() == 1)
                    return provider->plot_field(s.key, s.fields[0].key, target).ok;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
    // Draws window i's panels and the dock space for them, as the app does.
    void draw(int i, int frames)
    {
        ui::shell::SpectraAppShell& shell = *ui_[i]->app_shell;
        for (; frames > 0; --frames)
        {
            ImGui::NewFrame();
            shell.follow_shown_panels();
            shell.submit_dock_space(kWorkspace);
            shell.draw_movable_panels();
            ImGui::Render();
        }
    }
    // The windows of the last frame that are not docked beside the canvas.
    static std::vector<std::string> loose_windows()
    {
        std::vector<std::string> out;
        const ImGuiContext&      g = *ImGui::GetCurrentContext();
        for (const ImGuiWindow* w : g.Windows)
        {
            if (w->LastFrameActive != g.FrameCount || w->IsFallbackWindow || w->DockNodeAsHost)
                continue;
            const bool docked =
                w->DockNode && ImGui::DockNodeGetRootNode(w->DockNode)->IsDockSpace();
            const bool part = !w->DockNode && (w->Flags & ImGuiWindowFlags_ChildWindow);
            if (!docked && !part && std::string_view(w->Name) != "##SpectraDockHost")
                out.emplace_back(w->Name);
        }
        return out;
    }
    // Puts the mouse on `item` in the upper part of the window `title`; false when it has none.
    bool hover(int i, const std::string& title, const char* item)
    {
        ImGuiWindow* window = ImGui::FindWindowByName(title.c_str());
        if (!window)
            return false;
        const ImGuiID id = window->GetID(item);
        for (float y = 30.0f; y < 160.0f; y += 8.0f)
            for (float x = 8.0f; x < window->Size.x; x += 8.0f)
            {
                ImGui::GetIO().AddMousePosEvent(window->Pos.x + x, window->Pos.y + y);
                draw(i, 1);
                if (ImGui::GetCurrentContext()->HoveredId == id)
                    return true;
            }
        return false;
    }
    void click(int i)
    {
        for (const bool down : {true, false})
        {
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
            draw(i, 1);
        }
    }
    // The ROS panels window i shows, in kPanelIds order.
    std::vector<std::string> shown_panels(int i)
    {
        std::vector<std::string> out;
        for (const char* id : kPanelIds)
        {
            const auto* p = ui_[i]->app_shell->panels().find(id);
            if (p && p->visible())
                out.emplace_back(id);
        }
        return out;
    }
    std::vector<ui::Toast> errors(int i)
    {
        std::vector<ui::Toast> out;
        for (const ui::Toast& t : ui_[i]->toasts.toasts())
            if (t.kind == ui::ToastKind::Error)
                out.push_back(t);
        return out;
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
        bool provider = false;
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
        out.drops    = static_cast<int>(ui.imgui_ui->canvas_drop_target_count());
        out.provider = hosts_[i]->data_sidebar().find_provider("ros_topics") != nullptr;
        return out;
    }

    std::filesystem::path               config_;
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
// Installing spectra-ros changes nothing in Spectra itself.
TEST_F(RosPluginTest, SpectraHasNothingOfRosUntilItIsSwitchedOn)
{
    NativePluginLoader& loader = load(kDistro, /*switched_on=*/false);
    loader.attach_window(window(0));
    EXPECT_EQ(loader.loaded_count(), 0u);
    EXPECT_EQ(plugins_panel_native_rows(loader.status())[0],
              "ROS 2 — off: check to add it to Spectra");
}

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
        EXPECT_EQ(it.panels, 18) << "window " << i;
        EXPECT_EQ(it.visible, 0) << "window " << i;
        EXPECT_TRUE(it.menu) << "window " << i;
        EXPECT_EQ(it.menu_cmd, 30) << "window " << i;
        EXPECT_EQ(it.commands, 4) << "window " << i;
        EXPECT_EQ(it.scene, 1) << "window " << i;
        EXPECT_EQ(it.drops, 1) << "window " << i;
        EXPECT_TRUE(it.provider) << "window " << i;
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
    EXPECT_FALSE(gone.provider);
    EXPECT_EQ(items(1).panels, 18);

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

// Panels are docked by the title they are registered with: a window of another name
// opens on its own, outside the main window.
TEST_F(RosPluginTest, EveryPanelOpensDocked)
{
    load().attach_window(window(0));
    pass(0);
    const ImGuiScope      imgui;
    ui::shell::AppShell&  shell = *ui_[0]->app_shell;
    std::set<std::string> titles;
    for (const char* id : kPanelIds)
    {
        SCOPED_TRACE(id);
        const std::string title = shell.panels().find(id)->title();
        EXPECT_TRUE(titles.insert(title).second) << title << " is the title of two panels";
        shell.panels().set_visible(id, true);
        draw(0, 6);
        const ImGuiWindow* shown = ImGui::FindWindowByName(title.c_str());
        EXPECT_TRUE(shown && shown->LastFrameActive == ImGui::GetFrameCount())
            << "no window " << title;
        EXPECT_EQ(loose_windows(), std::vector<std::string>{});
        shell.panels().set_visible(id, false);
        draw(0, 2);
    }
}

TEST_F(RosPluginTest, EveryPanelLayoutIsDocked)
{
    load().attach_window(window(0));
    pass(0);
    const ImGuiScope imgui;
    for (const char* layout : {"default", "rviz", "rviz-plot", "monitor", "debug", "bag-review"})
    {
        SCOPED_TRACE(layout);
        ASSERT_TRUE(ui_[0]->cmd_registry.execute(std::string("ros.layout.") + layout));
        draw(0, 6);
        EXPECT_FALSE(shown_panels(0).empty());
        EXPECT_EQ(loose_windows(), std::vector<std::string>{});
    }
    // The scene has half of the window, in front of what shares its side.
    ASSERT_TRUE(ui_[0]->cmd_registry.execute("ros.layout.rviz"));
    draw(0, 6);
    const std::string  title = ui_[0]->app_shell->panels().find("ros.scene_viewport")->title();
    const ImGuiWindow* scene = ImGui::FindWindowByName(title.c_str());
    ASSERT_TRUE(scene && scene->DockNode);
    EXPECT_EQ(scene->DockNode->VisibleWindow, scene);
    EXPECT_GT(scene->Size.x, 0.45f * kWorkspace.w);
    EXPECT_FLOAT_EQ(scene->Pos.x + scene->Size.x, kWorkspace.x + kWorkspace.w);
}

// Topic Echo showed one line of a message and Log Viewer none.
TEST_F(RosPluginTest, TopicEchoAndLogViewerOpenHighEnoughToRead)
{
    load().attach_window(window(0));
    pass(0);
    const ImGuiScope imgui;
    auto&            panels = ui_[0]->app_shell->panels();
    for (const char* id : {"ros.topic_echo", "ros.log_viewer"})
    {
        SCOPED_TRACE(id);
        panels.set_visible(id, true);
        draw(0, 6);
        const ImGuiWindow* shown = ImGui::FindWindowByName(panels.find(id)->title().c_str());
        ASSERT_NE(shown, nullptr);
        EXPECT_GT(shown->Size.y, 0.4f * kWorkspace.h);
        panels.set_visible(id, false);
        draw(0, 2);
    }
}

// The Inspector opened as a tab over the scene, which is not updated under a tab.
TEST_F(RosPluginTest, TheInspectorLeavesTheSceneInView)
{
    load().attach_window(window(0));
    pass(0);
    const ImGuiScope imgui;
    ASSERT_TRUE(ui_[0]->cmd_registry.execute("ros.layout.rviz"));
    draw(0, 6);
    auto&              panels = ui_[0]->app_shell->panels();
    const ImGuiWindow* scene =
        ImGui::FindWindowByName(panels.find("ros.scene_viewport")->title().c_str());
    const ImGuiWindow* inspector =
        ImGui::FindWindowByName(panels.find("ros.inspector")->title().c_str());
    ASSERT_TRUE(scene && inspector && inspector->DockNode);
    EXPECT_NE(scene->DockNode, inspector->DockNode);
    // The core has an Inspector too.
    EXPECT_NE(panels.find("ros.inspector")->title(), panels.find("core.inspector")->title());
}

// "Live-edit" writes to the robot at once: only the user switches it on, and it stays
// as it was left.
TEST_F(RosPluginTest, LiveEditOfParametersIsTheUsersChoice)
{
    const ImGuiScope imgui;
    for (const bool was_on : {false, true, false})
    {
        SCOPED_TRACE(was_on);
        load().attach_window(window(0));
        pass(0);
        auto* panel = ui_[0]->app_shell->panels().find("ros.param_editor");
        panel->set_visible(true);
        draw(0, 6);
        // Only staged edits can be discarded.
        EXPECT_EQ(hover(0, panel->title(), "Discard"), !was_on);
        ASSERT_TRUE(hover(0, panel->title(), "Live-edit"));
        click(0);
        EXPECT_EQ(hover(0, panel->title(), "Discard"), was_on);
        loader_->shutdown();
        loader_.reset();
        hosts_[0].reset();
        ui_[0].reset();
    }
}

TEST_F(RosPluginTest, PlottedFieldReceivesSamples)
{
    NativePluginLoader& loader = load();
    WindowHost&         host   = window(0);
    loader.attach_window(host);
    ui::data_sidebar::DataProvider* provider = host.data_sidebar().find_provider("ros_topics");
    ASSERT_NE(provider, nullptr);

    ui_[0]->fig_mgr->create_figure();
    Figure* fig = ui_[0]->fig_mgr->active_figure();
    ASSERT_NE(fig, nullptr);
    Axes& ax = fig->subplot(1, 1, 1);

    auto pub_node = rclcpp::Node::make_shared("ros_plugin_test_pub");
    auto pub      = pub_node->create_publisher<std_msgs::msg::Float64>("/ros_plugin_test/x", 10);

    // The plugin's discovery finds the topic; the window's tick passes it on.
    ui::data_sidebar::DataSource source;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (source.fields.empty() && std::chrono::steady_clock::now() < deadline)
    {
        ui_[0]->run_background_ticks();
        std::vector<ui::data_sidebar::DataSource> sources;
        provider->list_sources(sources);
        for (auto& s : sources)
            if (s.name == "/ros_plugin_test/x")
                source = s;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(source.fields.size(), 1u);
    EXPECT_EQ(source.fields[0].name, "data");

    ui::data_sidebar::PlotTarget target;
    target.axes    = &ax;
    const auto res = provider->plot_field(source.key, source.fields[0].key, target);
    ASSERT_TRUE(res.ok) << res.message;
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* series = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(series, nullptr);
    const LineSeries& line = *series;

    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (line.point_count() < 3 && std::chrono::steady_clock::now() < until)
    {
        std_msgs::msg::Float64 msg;
        msg.data = 4.0;
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ui_[0]->run_background_ticks();
    }
    EXPECT_GE(line.point_count(), 3u);
    EXPECT_EQ(loader.status()[0].problem, "");
}

// ─── spectra --addon "ROS 2" ARGS... ─────────────────────────────────────────

TEST_F(RosPluginTest, PluginOfTheMainAppShowsNoAppIdentity)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    EXPECT_EQ(ui_[0]->title_app_name, "Spectra");
    EXPECT_EQ(ui_[0]->app_shell->status_bar().plugin_segment_count(), 0u);
    EXPECT_TRUE(shown_panels(0).empty());
}

TEST_F(RosPluginTest, StartedAsAnAppNamesItsWindowsAndShowsTheLayoutOnce)
{
    host_.args = std::vector<std::string>{"--layout", "monitor", "--node-name", "start_probe"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    pass(0);
    pass(1);
    for (int i = 0; i < 2; ++i)
    {
        EXPECT_EQ(ui_[i]->title_app_name, "Spectra ROS");
        EXPECT_EQ(ui_[i]->app_shell->status_bar().plugin_segment_count(), 1u);
    }
    EXPECT_EQ(shown_panels(0),
              (std::vector<std::string>{"ros.topic_list", "ros.topic_stats", "ros.diagnostics"}));
    EXPECT_TRUE(shown_panels(1).empty());   // the options are for the first window
    // Its panels come first in the rail.
    EXPECT_EQ(ui_[0]->app_shell->panels().all().front()->id(), "ros.topic_list");

    // A layout from the menu replaces the panels on screen.
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.layout.plot-only"));
    EXPECT_TRUE(shown_panels(0).empty());

    auto       probe    = rclcpp::Node::make_shared("ros_plugin_name_probe");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool       found    = false;
    while (!found && std::chrono::steady_clock::now() < deadline)
    {
        const auto names = probe->get_node_names();
        found            = std::find(names.begin(), names.end(), "/start_probe") != names.end();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_TRUE(found);

    loader.detach_window(*hosts_[0]);
    EXPECT_EQ(ui_[0]->title_app_name, "Spectra");
    EXPECT_EQ(ui_[0]->app_shell->status_bar().plugin_segment_count(), 0u);
    EXPECT_EQ(loader.status()[0].problem, "");
}

TEST_F(RosPluginTest, WrongStartOptionIsReported)
{
    host_.args = std::vector<std::string>{"--window", "1600x900"};
    load().attach_window(window(0));
    pass(0);
    ASSERT_EQ(errors(0).size(), 1u);
    EXPECT_EQ(errors(0)[0].detail, "unknown option --window");
    EXPECT_EQ(shown_panels(0).size(), 3u);   // and it starts as usual
}

TEST_F(RosPluginTest, StartTopicsFillTheGridAndWaitForTheirPublisher)
{
    host_.args                 = std::vector<std::string>{"--topics",
                                                          "/ros_start/a:data",
                                                          "/ros_start/b",
                                                          "/ros_start/c",
                                                          "--cols",
                                                          "2",
                                                          "--window-s",
                                                          "7"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    ASSERT_EQ(ui_[0]->fig_mgr->count(), 1u);
    Figure* fig = ui_[0]->fig_mgr->active_figure();
    ASSERT_NE(fig, nullptr);
    ASSERT_EQ(fig->axes().size(), 2u);
    ASSERT_EQ(fig->axes()[0]->series().size(), 2u);   // a, c
    ASSERT_EQ(fig->axes()[1]->series().size(), 1u);   // b
    EXPECT_EQ(fig->axes()[0]->series()[0]->label(), "/ros_start/a/data");
    EXPECT_FLOAT_EQ(fig->axes()[0]->presented_buffer_seconds(), 7.0f);
    const auto* line = dynamic_cast<const LineSeries*>(fig->axes()[1]->series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->point_count(), 0u);

    auto       node  = rclcpp::Node::make_shared("ros_plugin_start_pub");
    auto       pub   = node->create_publisher<std_msgs::msg::Float64>("/ros_start/b", 10);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (line->point_count() < 3 && std::chrono::steady_clock::now() < until)
    {
        std_msgs::msg::Float64 msg;
        msg.data = 1.0;
        pub->publish(msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pass(0);
    }
    EXPECT_GE(line->point_count(), 3u);
    EXPECT_EQ(line->label(), "/ros_start/b/data");
    EXPECT_TRUE(errors(0).empty());
    EXPECT_EQ(loader.status()[0].problem, "");
}

TEST_F(RosPluginTest, StartSessionBringsItsPanelsAndPlots)
{
    host_.args =
        std::vector<std::string>{"--session",
                                 SPECTRA_TEST_ROS_PRESET_DIR "/tuning.spectra-ros-session"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    EXPECT_EQ(shown_panels(0),
              (std::vector<std::string>{"ros.topic_list",
                                        "ros.topic_echo",
                                        "ros.topic_stats",
                                        "ros.log_viewer",
                                        "ros.node_graph"}));
    ASSERT_EQ(ui_[0]->fig_mgr->count(), 1u);
    Figure* fig = ui_[0]->fig_mgr->active_figure();
    ASSERT_EQ(fig->axes().size(), 4u);
    size_t series = 0;
    for (const auto& ax : fig->axes())
        series += ax->series().size();
    EXPECT_GE(series, 4u);
    EXPECT_EQ(ui_[0]->title_document(), "tuning.spectra-ros-session");
    EXPECT_TRUE(errors(0).empty());
}

TEST_F(RosPluginTest, LastSessionComesBackUnlessTopicsAreNamed)
{
    host_.args = std::vector<std::string>{"--topics", "/ros_last/a:data", "--window-s", "12"};
    load().attach_window(window(0));
    pass(0);
    ASSERT_NE(first_line(0), nullptr);
    first_line(0)->label("kept name");
    ui_[0]->app_shell->panels().set_visible("ros.topic_stats", false);
    loader_->detach_window(*hosts_[0]);
    loader_->shutdown();
    EXPECT_TRUE(std::filesystem::exists(config_ / "ros_autosave.session.json"));

    host_.args = std::vector<std::string>{};
    load().attach_window(window(1));
    pass(1);
    EXPECT_EQ(shown_panels(1), (std::vector<std::string>{"ros.topic_list", "ros.topic_echo"}));
    LineSeries* line = first_line(1);
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->label(), "kept name");
    EXPECT_FLOAT_EQ(ui_[1]->fig_mgr->active_figure()->axes()[0]->presented_buffer_seconds(), 12.0f);
    EXPECT_TRUE(receives(1, "/ros_last/a", *line));
    loader_->detach_window(*hosts_[1]);
    loader_->shutdown();

    host_.args = std::vector<std::string>{"--no-restore"};
    load().attach_window(window(0));
    pass(0);
    EXPECT_EQ(ui_[0]->fig_mgr->count(), 0u);
    EXPECT_EQ(shown_panels(0).size(), 3u);
    EXPECT_TRUE(errors(0).empty());
}

// Every figure of a session is a tab of its own, also with --topics and when
// it comes back as the last session.
TEST_F(RosPluginTest, FiguresOfASessionStayApart)
{
    host_.args = std::vector<std::string>{"--session",
                                          session_file({"/ros_two/a", "/ros_two/b"}),
                                          "--topics",
                                          "/ros_two/c:data"};
    load().attach_window(window(0));
    pass(0);
    const Bindings all = {{"ros:///ros_two/a#data"},
                          {"ros:///ros_two/b#data"},
                          {"ros:///ros_two/c#data"}};
    EXPECT_EQ(bindings(0), all);
    loader_->detach_window(*hosts_[0]);
    loader_->shutdown();

    host_.args = std::vector<std::string>{};
    load().attach_window(window(1));
    pass(1);
    EXPECT_EQ(bindings(1), all);
    EXPECT_TRUE(errors(1).empty());
}

TEST_F(RosPluginTest, LastSessionHasThePlotsOfEveryWindow)
{
    host_.args                 = std::vector<std::string>{"--topics", "/ros_win/a:data"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    pass(0);
    pass(1);
    EXPECT_TRUE(host_.files_.open(2, session_file({"/ros_win/b", "/ros_win/c"})));
    pass(1);
    ui_[0]->app_shell->panels().set_visible("ros.node_graph", true);
    loader.shutdown();

    host_.args = std::vector<std::string>{};
    load().attach_window(window(0));
    pass(0);
    EXPECT_EQ(bindings(0),
              (Bindings{{"ros:///ros_win/a#data"},
                        {"ros:///ros_win/b#data"},
                        {"ros:///ros_win/c#data"}}));
    const auto shown = shown_panels(0);   // of the first window
    EXPECT_EQ(std::count(shown.begin(), shown.end(), "ros.node_graph"), 1);

    // The plots of a window that closes while the app goes on are gone.
    loader_->attach_window(window(1));
    pass(1);
    EXPECT_TRUE(host_.files_.open(2, session_file({"/ros_win/d"})));
    pass(1);
    ASSERT_EQ(bindings(1).size(), 1u);
    loader_->detach_window(*hosts_[1]);
    pass(0);
    loader_->shutdown();
    load().attach_window(window(1));
    pass(1);
    EXPECT_EQ(bindings(1).size(), 3u);
}

// Off and on again in the Plugins panel: nothing is opened twice, and the last
// session goes on being kept.
TEST_F(RosPluginTest, LastSessionSurvivesTheSwitch)
{
    host_.args                 = std::vector<std::string>{"--topics", "/ros_switch/a:data"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    ui_[0]->app_shell->panels().set_visible("ros.node_graph", true);
    const auto panels = shown_panels(0);
    ASSERT_TRUE(loader.set_enabled("ROS 2", false));
    pass(0);
    ASSERT_TRUE(loader.set_enabled("ROS 2", true));
    pass(0);
    EXPECT_EQ(bindings(0), (Bindings{{"ros:///ros_switch/a#data"}}));
    EXPECT_EQ(shown_panels(0), panels);
    EXPECT_TRUE(host_.files_.open(1, session_file({"/ros_switch/b"})));
    pass(0);
    loader.shutdown();

    host_.args = std::vector<std::string>{};
    load().attach_window(window(1));
    pass(1);
    EXPECT_EQ(bindings(1), (Bindings{{"ros:///ros_switch/a#data"}, {"ros:///ros_switch/b#data"}}));
}

// A plot that cannot be read this time (its message package is not sourced, say)
// is still part of the session.
TEST_F(RosPluginTest, PlotsThatFailStayInTheLastSession)
{
    host_.args = std::vector<std::string>{"--topics", "/ros_fail/a:nope", "/ros_fail/a:data"};
    load().attach_window(window(0));
    pass(0);
    const auto& series = ui_[0]->fig_mgr->active_figure()->axes()[0]->series();
    ASSERT_EQ(series.size(), 2u);
    // Waited for its topic and failed.
    ASSERT_TRUE(receives(0, "/ros_fail/a", dynamic_cast<LineSeries&>(*series[1])));
    // Fails at once: the topic is known by now.
    EXPECT_TRUE(host_.files_.open(1, session_file({"/ros_fail/a"}, "nope")));
    pass(0);
    const Bindings all = {{"ros:///ros_fail/a#nope", "ros:///ros_fail/a#data"},
                          {"ros:///ros_fail/a#nope"}};
    EXPECT_EQ(bindings(0), all);
    loader_->shutdown();

    host_.args = std::vector<std::string>{};
    load().attach_window(window(1));
    pass(1);
    EXPECT_EQ(bindings(1), all);
}

// A tab dragged to another window, and the add-on switched off and on: the
// lines go on with the samples they have.
TEST_F(RosPluginTest, LiveLinesGoOnInAnotherWindow)
{
    host_.args                 = std::vector<std::string>{"--topics", "/ros_move/a:data"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    pass(0);
    LineSeries* line = first_line(0);
    ASSERT_NE(line, nullptr);
    ASSERT_TRUE(receives(0, "/ros_move/a", *line));

    const FigureId id = ui_[0]->fig_mgr->active_index();
    ui_[1]->fig_mgr->add_figure(id, ui_[0]->fig_mgr->remove_figure(id));
    pass(0);
    pass(1);
    const size_t moved = line->point_count();
    ASSERT_GE(moved, 3u);
    EXPECT_TRUE(receives(1, "/ros_move/a", *line, moved + 3));

    ASSERT_TRUE(loader.set_enabled("ROS 2", false));
    ASSERT_TRUE(loader.set_enabled("ROS 2", true));
    pass(1);
    const size_t back = line->point_count();
    ASSERT_GE(back, moved);
    EXPECT_TRUE(receives(1, "/ros_move/a", *line, back + 3));
    EXPECT_EQ(loader.status()[0].problem, "");
}

// Every window keeps its own clock, history and panels while the add-on is
// switched off, in the main app and as an application of its own.
TEST_F(RosPluginTest, SwitchKeepsTheSettingsOfEveryWindow)
{
    const auto settings = [this](int i)
    { return ui_[i]->addon_settings.capture(AddonSettings::Target::File)["ROS 2"]; };
    for (const bool as_app : {false, true})
    {
        SCOPED_TRACE(as_app ? "application" : "main app");
        host_.args.reset();
        if (as_app)
            host_.args = std::vector<std::string>{"--no-restore"};
        NativePluginLoader& loader = load();
        loader.attach_window(window(0));
        loader.attach_window(window(1));
        for (const int i : {0, 1})
        {
            pass(i);
            ui_[i]->addon_settings.restore(
                {{"ROS 2",
                  std::string(R"({"version": 3, "time_source": "header-stamp", "history_s": )")
                      + (i == 0 ? "120.0" : "60.0") + "}"}});
            ui_[i]->app_shell->panels().set_visible(i == 0 ? "ros.node_graph" : "ros.log_viewer",
                                                    true);
        }
        const std::string              set[]    = {settings(0), settings(1)};
        const std::vector<std::string> panels[] = {shown_panels(0), shown_panels(1)};
        ASSERT_NE(set[0], set[1]);
        ASSERT_NE(set[1].find("header-stamp"), std::string::npos) << set[1];
        ASSERT_TRUE(loader.set_enabled("ROS 2", false));
        pass(0);
        pass(1);
        ASSERT_TRUE(loader.set_enabled("ROS 2", true));
        for (const int i : {0, 1})
        {
            SCOPED_TRACE(i);
            pass(i);
            EXPECT_EQ(settings(i), set[i]);
            EXPECT_EQ(shown_panels(i), panels[i]);
        }
        EXPECT_EQ(loader.status()[0].problem, "");
        loader.shutdown();
    }
}

// A tab dragged to another window while its bag is still read: the plot is
// filled there.
TEST_F(RosPluginTest, BagLineMovedWhileLoadingIsFilledInTheOtherWindow)
{
    const auto bag = float64_test_bag::write("plugin_moved", "/b/moved", {1, 2, 3});
    ASSERT_FALSE(bag.storage.empty());
    host_.args                 = std::vector<std::string>{bag.folder, "--topics", "/b/moved"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    ASSERT_TRUE(opens(0, bag.folder));
    LineSeries* line = first_line(0);
    ASSERT_NE(line, nullptr);
    ASSERT_EQ(line->point_count(), 0u);   // asked for in this pass
    const FigureId id = ui_[0]->fig_mgr->active_index();
    ui_[1]->fig_mgr->add_figure(id, ui_[0]->fig_mgr->remove_figure(id));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (line->point_count() < 3 && std::chrono::steady_clock::now() < until)
    {
        pass(0);
        pass(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(line->point_count(), 3u);
    EXPECT_EQ(loader.status()[0].problem, "");
}

// A plugin of the main app restores nothing and writes no session.
TEST_F(RosPluginTest, MainAppKeepsNoLastSession)
{
    load().attach_window(window(0));
    pass(0);
    loader_->detach_window(*hosts_[0]);
    EXPECT_FALSE(std::filesystem::exists(config_ / "ros_autosave.session.json"));
}

TEST_F(RosPluginTest, LayoutBringsLivePlotsAndRosSettingsBack)
{
    host_.args = std::vector<std::string>{"--topics", "/ros_layout/a:data", "--window-s", "9"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    Figure* fig = ui_[0]->fig_mgr->active_figure();
    ASSERT_NE(first_line(0), nullptr);
    EXPECT_EQ(first_line(0)->data_binding(), "ros:///ros_layout/a#data");
    WorkspaceData data = Workspace::capture({fig}, 0, "", false, 0.0f, false);
    Workspace::make_layout(data);
    data.addon_settings = ui_[0]->addon_settings.capture(AddonSettings::Target::Layout);
    ASSERT_EQ(data.addon_settings.count("ROS 2"), 1u);
    EXPECT_EQ(data.addon_settings["ROS 2"].find("spectra_ros"), std::string::npos);   // the node

    // Into another window, as File > Open Layout does it.
    loader.attach_window(window(1));
    pass(1);
    ui_[1]->addon_settings.restore(data.addon_settings);
    const auto opened = instantiate_layout(data, registry_, ui_[1]->layout_session.resolver());
    ASSERT_EQ(opened.slots.size(), 1u);
    EXPECT_EQ(opened.slots[0].result.status, BindingStatus::Waiting);
    const FigureId id = opened.figure_ids[0];
    ui_[1]->fig_mgr->add_figure(id, FigureState(id, registry_.get(id)));
    const Axes& ax = *registry_.get(id)->axes()[0];
    ASSERT_EQ(ax.series().size(), 1u);   // bound, not added a second time
    EXPECT_FLOAT_EQ(ax.presented_buffer_seconds(), 9.0f);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_TRUE(receives(1, "/ros_layout/a", *line));
    EXPECT_EQ(loader.status()[0].problem, "");
}

// File > Save keeps the samples; the plots go on when asked to.
TEST_F(RosPluginTest, SavedPlotsReconnectOnCommand)
{
    host_.args                 = std::vector<std::string>{"--topics", "/ros_doc/a:data"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    ASSERT_NE(first_line(0), nullptr);
    ASSERT_TRUE(receives(0, "/ros_doc/a", *first_line(0)));
    const auto settings = ui_[0]->addon_settings.capture(AddonSettings::Target::File);

    // Another window with the figure as a document brings it: only samples.
    loader.attach_window(window(1));
    pass(1);
    auto                      fig = std::make_unique<Figure>();
    const std::vector<double> x(50, 1.0);
    Axes&                     ax   = fig->subplot(1, 1, 1);
    LineSeries&               line = ax.line();
    line.set_x(std::span<const double>(x));
    line.set_y(std::span<const double>(x));
    ax.presented_buffer(30.0f);
    const FigureId id = registry_.register_figure(std::move(fig));
    ui_[1]->fig_mgr->add_figure(id, FigureState(id, registry_.get(id)));
    ui_[1]->addon_settings.restore(settings);
    pass(1);
    EXPECT_EQ(line.point_count(), 50u);
    EXPECT_EQ(line.data_binding(), "ros:///ros_doc/a#data");
    // Nothing comes in: not a live plot, and a message offers to make it one.
    EXPECT_FALSE(ax.has_presented_buffer());
    const std::optional<AxisLimits> view = ax.explicit_xlim();
    ASSERT_TRUE(view.has_value());
    EXPECT_DOUBLE_EQ(view->max, 1.0);
    ASSERT_FALSE(ui_[1]->toasts.toasts().empty());
    const ui::Toast offer = ui_[1]->toasts.toasts().back();
    EXPECT_EQ(offer.title, "1 ROS plot shows recorded samples");
    EXPECT_EQ(offer.action_label, "Reconnect");
    ASSERT_TRUE(offer.action);

    offer.action();
    EXPECT_EQ(line.point_count(), 0u);
    EXPECT_TRUE(ax.has_presented_buffer());
    EXPECT_TRUE(receives(1, "/ros_doc/a", line));

    // The recorded samples are nowhere else: Undo brings them back.
    ASSERT_TRUE(ui_[1]->undo_mgr.undo());
    pass(1);
    ASSERT_EQ(line.point_count(), 50u);
    EXPECT_DOUBLE_EQ(line.y_offset() + line.y_at(49), 1.0);
    EXPECT_FALSE(ax.has_presented_buffer());
    ASSERT_TRUE(ui_[1]->undo_mgr.redo());
    EXPECT_EQ(line.point_count(), 0u);
    EXPECT_TRUE(receives(1, "/ros_doc/a", line));

    EXPECT_FALSE(ui_[1]->toasts.toasts().empty());
    EXPECT_TRUE(ui_[1]->cmd_registry.execute("ros.reconnect_plots"));
    EXPECT_EQ(ui_[1]->toasts.toasts().back().title, "No saved ROS plots to reconnect");
    EXPECT_EQ(loader.status()[0].problem, "");
}

TEST_F(RosPluginTest, FixedFrameMenuChoosesTheSceneFrame)
{
    host_.args = std::vector<std::string>{"--session", (config_ / "s.json").string()};
    std::ofstream(config_ / "s.json") << R"({"version": 3, "scene": {"fixed_frame": "odom"}})";
    load().attach_window(window(0));
    pass(0);
    const auto frames = [&]() -> const std::vector<ui::shell::MenuAction>&
    {
        for (const auto& item : ui_[0]->app_shell->menu_bar().menu("ROS").items())
            if (item.label == "Fixed Frame")
                return item.submenu;
        throw std::runtime_error("no Fixed Frame menu");
    };
    ASSERT_EQ(frames().size(), 2u);
    EXPECT_EQ(frames()[0].label, "Automatic");
    EXPECT_FALSE(frames()[0].checked());
    EXPECT_EQ(frames()[1].label, "odom");
    EXPECT_TRUE(frames()[1].checked());
    frames()[0].on_click();
    EXPECT_TRUE(frames()[0].checked());
}

// An empty 3D view starts with a grid, which is no reason to mark a file.
TEST_F(RosPluginTest, ShownSceneStartsWithAGrid)
{
    load().attach_window(window(0));
    pass(0);
    ui_[0]->app_shell->panels().set_visible("ros.scene_viewport", true);
    pass(0);
    EXPECT_TRUE(ui_[0]->addon_settings.capture(AddonSettings::Target::File).empty());
    // With something else of ROS in the window, the grid is saved too.
    ui_[0]->fig_mgr->queue_create([](FigureId) {});
    ui_[0]->fig_mgr->process_pending();
    ui_[0]->fig_mgr->active_figure()->subplot(1, 1, 1).line().set_data_binding("ros:///g#x");
    const auto saved = ui_[0]->addon_settings.capture(AddonSettings::Target::File);
    ASSERT_EQ(saved.count("ROS 2"), 1u);
    EXPECT_NE(saved.at("ROS 2").find("\"grid\""), std::string::npos);
}

// The displays are the process's: a change in one window is no edit of the
// file that is open in another.
TEST_F(RosPluginTest, DisplaysOfOneWindowDoNotModifyAnother)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    const auto next_check = [&]
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        pass(0);
        pass(1);
    };
    pass(0);
    pass(1);
    next_check();
    next_check();
    ASSERT_FALSE(ui_[1]->document.is_modified());
    const auto settings = [](const std::string& displays) -> AddonSettings::Map
    { return {{"ROS 2", R"({"version": 3, "scene": {"displays": [)" + displays + "]}}"}}; };
    ui_[0]->addon_settings.restore(settings(R"({"type_id": "grid"}, {"type_id": "grid"})"));
    next_check();
    EXPECT_FALSE(ui_[1]->document.is_modified());
    EXPECT_FALSE(ui_[0]->document.is_modified());   // it was opened, not edited
    // The window that shows them does watch them.
    ui_[1]->addon_settings.restore(settings(""));
    next_check();
    EXPECT_TRUE(ui_[0]->document.is_modified());
}

TEST_F(RosPluginTest, AnImageWindowAloneKeepsTheAppDrawing)
{
    load().attach_window(window(0));
    const auto restore = [&](const std::string& blob)
    {
        ui_[0]->addon_settings.restore(
            {{"ROS 2",
              R"({"version": 3, "scene": {"displays": [{"type_id": "image", "topic": "/camera", )"
              R"("enabled": true, "config_blob": ")"
                  + blob + R"("}]}})"}});
        pass(0);
        return ui_[0]->run_background_ticks();
    };
    EXPECT_FALSE(restore("topic=/camera;panel_visible=0"));
    EXPECT_TRUE(restore("topic=/camera;panel_visible=1"));
    EXPECT_TRUE(shown_panels(0).empty());
}

TEST_F(RosPluginTest, FilesWithoutRosStoreNothingOfIt)
{
    load().attach_window(window(0));
    pass(0);
    EXPECT_TRUE(ui_[0]->addon_settings.capture(AddonSettings::Target::File).empty());
}

TEST_F(RosPluginTest, FileOpenTakesSessionsOfSpectraRos)
{
    load().attach_window(window(0));
    EXPECT_TRUE(host_.files_.open(1, SPECTRA_TEST_ROS_PRESET_DIR "/tuning.spectra-ros-session"));
    pass(0);
    EXPECT_EQ(ui_[0]->fig_mgr->count(), 1u);
    EXPECT_TRUE(errors(0).empty());
}

TEST_F(RosPluginTest, MissingStartSessionIsReported)
{
    host_.args = std::vector<std::string>{"--session", "/nowhere/x.spectra-ros-session"};
    load().attach_window(window(0));
    pass(0);
    EXPECT_EQ(errors(0).size(), 1u);
    EXPECT_EQ(shown_panels(0).size(), 3u);   // the default layout instead
}

TEST_F(RosPluginTest, OpenBagWithoutDialogsSaysSo)
{
    NativePluginLoader& loader = load();
    WindowHost&         host   = window(0);
    loader.attach_window(host);
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.open_bag"));
    ASSERT_EQ(errors(0).size(), 1u);
    EXPECT_NE(errors(0)[0].detail.find("dialogs are switched off"), std::string::npos);
}

#ifdef SPECTRA_ROS2_BAG

TEST_F(RosPluginTest, Db3ReaderRegisteredWhileLoaded)
{
    const auto bag = float64_test_bag::write("plugin_reader", "/b/x", {1, 2, 3});
    ASSERT_FALSE(bag.storage.empty());
    EXPECT_EQ(host_.log_readers_.detect(bag.storage), "");

    NativePluginLoader& loader = load();
    ASSERT_EQ(loader.loaded_count(), 1u);
    EXPECT_EQ(host_.log_readers_.detect(bag.storage), "ROS 2 bag (SQLite)");
    EXPECT_TRUE(host_.files_.handles(bag.storage));
    EXPECT_TRUE(host_.files_.handles(bag.folder));

    loader.shutdown();
    EXPECT_EQ(host_.log_readers_.detect(bag.storage), "");
    EXPECT_FALSE(host_.files_.handles(bag.storage));
}

TEST_F(RosPluginTest, OpeningABagFeedsThePlayerAndTheLogBrowser)
{
    const auto bag = float64_test_bag::write("plugin_open", "/b/x", {1, 2, 3, 4});
    ASSERT_FALSE(bag.storage.empty());
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    auto&                        menu0  = ui_[0]->app_shell->menu_bar().menu("ROS");
    const ui::shell::MenuAction* close0 = find_menu_item(menu0.items(), "ros.close_bag");
    ASSERT_NE(close0, nullptr);
    ASSERT_TRUE(close0->enabled);
    EXPECT_FALSE(close0->enabled());

    // A bag file: the player opens it, the window shows Bag Playback, and the
    // app goes on to open the file in its Log Browser.
    EXPECT_FALSE(host_.files_.open(1, bag.storage));
    ASSERT_TRUE(opens(0, bag.storage));
    EXPECT_TRUE(close0->enabled());
    EXPECT_TRUE(ui_[0]->app_shell->panels().find("ros.bag_playback")->visible());
    EXPECT_FALSE(ui_[1]->app_shell->panels().find("ros.bag_playback")->visible());
    const ui::shell::MenuAction* close1 =
        find_menu_item(ui_[1]->app_shell->menu_bar().menu("ROS").items(), "ros.close_bag");
    ASSERT_NE(close1, nullptr);
    EXPECT_TRUE(close1->enabled());   // one bag for the process

    // A bag folder: opened here, its storage file goes to the Log Browser.
    std::vector<std::string> offered;
    ui_[1]->open_file_fn = [&](const std::string& path)
    {
        offered.push_back(path);
        return host_.files_.open(2, path);   // as the app's open path would
    };
    EXPECT_TRUE(host_.files_.open(2, bag.folder));
    ASSERT_TRUE(opens(1, bag.folder));
    ASSERT_EQ(offered.size(), 1u);
    EXPECT_EQ(offered[0], bag.storage);
    EXPECT_TRUE(ui_[1]->app_shell->panels().find("ros.bag_playback")->visible());

    // A folder that is not a bag is not the plugin's.
    const std::string empty = bag.folder + "_empty";
    std::filesystem::create_directories(empty);
    EXPECT_FALSE(host_.files_.open(1, empty));
    EXPECT_EQ(loader.status()[0].problem, "");
}

    #ifdef SPECTRA_ROSBAG2_COMPRESSION
// The app cannot read a compressed file of a bag: it is not offered one.
TEST_F(RosPluginTest, ACompressedBagFileIsOpenedByThePluginAlone)
{
    const auto bag = float64_test_bag::write("plugin_packed", "/b/x", {1, 2});
    ASSERT_FALSE(bag.storage.empty());
    const std::string packed =
        rosbag2_compression::CompressionFactory().create_compressor("zstd")->compress_uri(
            bag.storage);
    ASSERT_EQ(packed, bag.storage + ".zstd");
    load().attach_window(window(0));
    std::vector<std::string> offered;
    ui_[0]->open_file_fn = [&](const std::string& path)
    {
        offered.push_back(path);
        return true;
    };
    EXPECT_TRUE(host_.files_.open(1, packed));
    ASSERT_TRUE(opens(0, packed));
    EXPECT_TRUE(offered.empty());

    // Not every .zstd file is a bag.
    EXPECT_FALSE(host_.files_.open(1, bag.folder + ".tar.zstd"));
}
    #endif

// Every .mcap goes to the plugin first; one that is not a ROS 2 bag leaves the
// open bag alone and goes on to the app.
TEST_F(RosPluginTest, NonBagMcapKeepsTheOpenBag)
{
    const auto bag = float64_test_bag::write("plugin_keep", "/b/x", {1, 2});
    ASSERT_FALSE(bag.storage.empty());
    const std::string other = bag.folder + "_other.mcap";
    {
        std::ofstream out(other, std::ios::binary);
        out << "not a ROS 2 bag, just some bytes";
    }
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    EXPECT_FALSE(host_.files_.open(1, bag.storage));
    ASSERT_TRUE(opens(0, bag.storage));
    const ui::shell::MenuAction* close =
        find_menu_item(ui_[0]->app_shell->menu_bar().menu("ROS").items(), "ros.close_bag");
    ASSERT_NE(close, nullptr);
    ASSERT_TRUE(close->enabled());

    EXPECT_FALSE(host_.files_.open(1, other));
    for (int i = 0; i < 50; ++i)
    {
        pass(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(close->enabled());
    EXPECT_EQ(hosts_[0]->data_sidebar().status(), "Opened ROS bag " + bag.storage);
    EXPECT_TRUE(errors(0).empty());
    EXPECT_EQ(loader.status()[0].problem, "");
}

// Switched off in the Plugins panel, the plugin opens no bag: the app opens
// the file as it would without it.
TEST_F(RosPluginTest, SwitchedOffPluginOpensNoBag)
{
    const auto bag = float64_test_bag::write("plugin_off", "/b/x", {1, 2});
    ASSERT_FALSE(bag.storage.empty());
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    ASSERT_TRUE(loader.set_enabled("ROS 2", false));
    EXPECT_FALSE(host_.files_.open(1, bag.folder));
    EXPECT_FALSE(host_.files_.open(1, bag.storage));

    ASSERT_TRUE(loader.set_enabled("ROS 2", true));
    const ui::shell::MenuAction* close =
        find_menu_item(ui_[0]->app_shell->menu_bar().menu("ROS").items(), "ros.close_bag");
    ASSERT_NE(close, nullptr);
    EXPECT_FALSE(close->enabled());
}

// spectra --addon "ROS 2" BAG --topics T: the plot shows the recording, the
// Log Browser is left alone.
TEST_F(RosPluginTest, StartBagIsOpenedAndItsTopicsPlotted)
{
    const auto bag = float64_test_bag::write("plugin_start", "/b/x", {1, 2, 3, 4});
    ASSERT_FALSE(bag.storage.empty());
    host_.args = std::vector<std::string>{bag.folder, "--rate", "2", "--topics", "/b/x"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    bool offered         = false;
    ui_[0]->open_file_fn = [&](const std::string&) { return offered = true; };
    ASSERT_TRUE(opens(0, bag.folder));
    EXPECT_FALSE(offered);
    EXPECT_EQ(shown_panels(0), (std::vector<std::string>{"ros.bag_info", "ros.bag_playback"}));
    EXPECT_EQ(ui_[0]->title_document(), std::filesystem::path(bag.folder).filename().string());
    ASSERT_EQ(ui_[0]->fig_mgr->count(), 1u);
    const auto& ax = *ui_[0]->fig_mgr->active_figure()->axes()[0];
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (line->point_count() < 4 && std::chrono::steady_clock::now() < until)
    {
        pass(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(line->point_count(), 4u);
    EXPECT_EQ(line->label(), "/b/x/data");
    EXPECT_EQ(loader.status()[0].problem, "");
}

// QA S7-33: the second plot of a topic was not on the time axis of the first.
TEST_F(RosPluginTest, PlotsOfTopicsShareTheirTimeAxis)
{
    const auto bag = float64_test_bag::write("plugin_link", "/b/x", {1, 2, 3, 4});
    ASSERT_FALSE(bag.storage.empty());
    host_.args = std::vector<std::string>{bag.folder, "--topics", "/b/x"};
    load().attach_window(window(0));
    ASSERT_TRUE(opens(0, bag.folder));
    ASSERT_EQ(ui_[0]->fig_mgr->count(), 1u);
    Figure& fig   = *ui_[0]->fig_mgr->active_figure();
    Axes&   first = *fig.axes_mut()[0];
    auto&   links = ui_[0]->axis_link_mgr;

    Axes& second = fig.subplot(2, 1, 2);
    ASSERT_TRUE(plot_in(0, "/b/x", second));
    EXPECT_TRUE(axes_all_linked(links, {&first, &second}, LinkAxis::X));

    // Once they are unlinked they stay so.
    unlink_axes(links, {&first, &second}, LinkAxis::X);
    Axes& third = fig.subplot(3, 1, 3);
    ASSERT_TRUE(plot_in(0, "/b/x", third));
    EXPECT_TRUE(links.groups().empty());
}

// A plot of something else has its own x axis.
TEST_F(RosPluginTest, ATopicIsNotLinkedToOtherData)
{
    const auto bag = float64_test_bag::write("plugin_no_link", "/b/x", {1, 2, 3, 4});
    ASSERT_FALSE(bag.storage.empty());
    host_.args = std::vector<std::string>{bag.folder};
    load().attach_window(window(0));
    ASSERT_TRUE(opens(0, bag.folder));
    ui_[0]->fig_mgr->create_figure();
    Figure& fig = *ui_[0]->fig_mgr->active_figure();
    fig.subplot(2, 1, 1).line(std::vector<float>{0.0f, 900.0f}, std::vector<float>{0.0f, 1.0f});
    ASSERT_TRUE(plot_in(0, "/b/x", fig.subplot(2, 1, 2)));
    EXPECT_TRUE(ui_[0]->axis_link_mgr.groups().empty());
}

// A session opened by the user shows its own bag, not the one that happens to be open.
TEST_F(RosPluginTest, ASessionOpensItsOwnBag)
{
    const auto mine  = float64_test_bag::write("plugin_session_bag", "/b/x", {1, 2, 3, 4});
    const auto other = float64_test_bag::write("plugin_other_bag", "/b/x", {7, 8});
    ASSERT_FALSE(mine.storage.empty());
    ASSERT_FALSE(other.storage.empty());
    load().attach_window(window(0));
    EXPECT_FALSE(host_.files_.open(1, other.storage));
    ASSERT_TRUE(opens(0, other.storage));

    const auto points = [&](size_t count)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < until)
        {
            pass(0);
            const Figure* fig = ui_[0]->fig_mgr->active_figure();
            if (fig && !fig->axes().empty() && !fig->axes()[0]->series().empty()
                && dynamic_cast<const LineSeries&>(*fig->axes()[0]->series()[0]).point_count()
                       == count)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    EXPECT_TRUE(host_.files_.open(1, session_file({"/b/x"}, "data", mine.folder)));
    EXPECT_TRUE(points(4));
    EXPECT_TRUE(ui_[0]->toasts.toasts().empty());

    // It was moved: the plots have another source, and the user is told.
    EXPECT_TRUE(host_.files_.open(1, session_file({"/b/x"}, "data", "/nowhere/run_7")));
    pass(0);
    ASSERT_EQ(ui_[0]->toasts.toasts().size(), 1u);
    const ui::Toast& toast = ui_[0]->toasts.toasts().back();
    EXPECT_NE(toast.detail.find("/nowhere/run_7"), std::string::npos) << toast.detail;
    EXPECT_NE(toast.detail.find(mine.folder), std::string::npos) << toast.detail;
}

// Both on the command line: --bag is meant for this start.
TEST_F(RosPluginTest, TheBagOfTheCommandLineStaysOpen)
{
    const auto mine  = float64_test_bag::write("plugin_cli_bag", "/b/x", {1, 2, 3, 4});
    const auto other = float64_test_bag::write("plugin_cli_other", "/b/x", {7, 8});
    ASSERT_FALSE(mine.storage.empty());
    ASSERT_FALSE(other.storage.empty());
    host_.args = std::vector<std::string>{"--bag",
                                          mine.folder,
                                          "--session",
                                          session_file({"/b/x"}, "data", other.folder)};
    load().attach_window(window(0));
    ASSERT_TRUE(opens(0, mine.folder));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    size_t     count = 0;
    while (count == 0 && std::chrono::steady_clock::now() < until)
    {
        pass(0);
        if (const Figure* fig = ui_[0]->fig_mgr->active_figure();
            fig && !fig->axes().empty() && !fig->axes()[0]->series().empty())
            count = dynamic_cast<const LineSeries&>(*fig->axes()[0]->series()[0]).point_count();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(count, 4u);
}

TEST_F(RosPluginTest, PlotsOfAClosedBagStayInTheLastSession)
{
    const auto bag = float64_test_bag::write("plugin_closed", "/b/closed", {1, 2, 3});
    ASSERT_FALSE(bag.storage.empty());
    host_.args = std::vector<std::string>{bag.folder, "--topics", "/b/closed"};
    load().attach_window(window(0));
    ASSERT_TRUE(opens(0, bag.folder));
    const Bindings all = {{"ros:///b/closed#data"}};
    ASSERT_EQ(bindings(0), all);
    ui_[0]->cmd_registry.execute("ros.close_bag");
    pass(0);
    loader_->shutdown();

    host_.args = std::vector<std::string>{};
    load().attach_window(window(1));
    pass(1);
    EXPECT_EQ(bindings(1), all);
}

// A plot waiting for a live topic is answered by a bag that has it.
TEST_F(RosPluginTest, WaitingPlotIsFilledFromABagOpenedLater)
{
    const auto bag = float64_test_bag::write("plugin_wait", "/b/wait", {1, 2, 3});
    ASSERT_FALSE(bag.storage.empty());
    host_.args                 = std::vector<std::string>{"--topics", "/b/wait"};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    auto& ax = *ui_[0]->fig_mgr->active_figure()->axes_mut()[0];
    ASSERT_EQ(ax.series().size(), 1u);
    const auto* line = dynamic_cast<const LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    // One on the right y axis waits like the others.
    LineSeries& right = ax.twinx().line();
    right.set_data_binding("ros:///b/wait#data");
    ui_[0]->cmd_registry.execute("ros.reconnect_plots");
    host_.files_.open(1, bag.storage);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (line->point_count() < 3 && std::chrono::steady_clock::now() < until)
    {
        pass(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    pass(0);
    EXPECT_EQ(line->point_count(), 3u);
    EXPECT_EQ(line->label(), "/b/wait/data");
    EXPECT_EQ(right.point_count(), 3u);
}

// Space plays the bag while one is open, and does what it did before after.
TEST_F(RosPluginTest, KeysDriveTheOpenBagOnly)
{
    const auto bag = float64_test_bag::write("plugin_keys", "/b/x", {1, 2, 3});
    ASSERT_FALSE(bag.storage.empty());
    load().attach_window(window(0));
    ShortcutManager& shortcuts = ui_[0]->shortcut_mgr;
    shortcuts.set_command_registry(&ui_[0]->cmd_registry);
    int played = 0;
    ui_[0]->cmd_registry.register_command("anim.toggle_play", "Play", [&] { ++played; });
    const Shortcut space = Shortcut::from_string("Space");
    ASSERT_TRUE(space.valid());
    shortcuts.bind(space, "anim.toggle_play");
    auto press = [&] { return shortcuts.on_key(space.key, 1, 0); };

    pass(0);
    EXPECT_TRUE(press());
    EXPECT_EQ(played, 1);
    host_.files_.open(1, bag.storage);
    ASSERT_TRUE(opens(0, bag.storage));
    EXPECT_TRUE(press());
    EXPECT_EQ(played, 1);
    EXPECT_EQ(shortcuts.command_for_shortcut(space), "anim.toggle_play");
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.close_bag"));
    pass(0);
    EXPECT_TRUE(press());
    EXPECT_EQ(played, 2);
}

// Ctrl+Z in the Parameter Editor is for the parameters, and leaves the plots alone.
TEST_F(RosPluginTest, UndoKeyInTheParameterEditorIsItsOwn)
{
    load().attach_window(window(0));
    ShortcutManager& shortcuts = ui_[0]->shortcut_mgr;
    shortcuts.set_command_registry(&ui_[0]->cmd_registry);
    int undone = 0;
    ui_[0]->cmd_registry.register_command("edit.undo", "Undo", [&] { ++undone; });
    const Shortcut undo = Shortcut::from_string("Ctrl+Z");
    ASSERT_TRUE(undo.valid());
    shortcuts.bind(undo, "edit.undo");
    auto press = [&] { return shortcuts.on_key(undo.key, 1, static_cast<int>(undo.mods)); };

    const ImGuiScope     imgui;
    ui::shell::AppShell& shell = *ui_[0]->app_shell;
    const std::string    title = shell.panels().find("ros.param_editor")->title();
    shell.panels().set_visible("ros.param_editor", true);
    draw(0, 6);
    for (const bool focused : {false, true, false})
    {
        SCOPED_TRACE(focused);
        ImGui::SetWindowFocus(focused ? title.c_str() : nullptr);
        draw(0, 3);
        pass(0);
        const int before = undone;
        EXPECT_TRUE(press());
        EXPECT_EQ(undone - before, focused ? 0 : 1);
    }
    // Closed with the focus in it.
    ImGui::SetWindowFocus(title.c_str());
    draw(0, 3);
    pass(0);
    shell.panels().set_visible("ros.param_editor", false);
    draw(0, 3);
    EXPECT_TRUE(press());
    EXPECT_EQ(undone, 3);
}

TEST_F(RosPluginTest, RecordCommandStartsAndStops)
{
    namespace fs        = std::filesystem;
    const fs::path home = fs::temp_directory_path() / "spectra_plugin_record_home";
    fs::remove_all(home);
    fs::create_directories(home);
    const char*       old_home = std::getenv("HOME");
    const std::string keep     = old_home ? old_home : "";
    setenv("HOME", home.c_str(), 1);

    auto                node = rclcpp::Node::make_shared("ros_plugin_record_pub");
    auto                pub  = node->create_publisher<std_msgs::msg::Float64>("/ros_record/a", 10);
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    auto recording = [&] { return ui_[0]->app_shell->status_bar().plugin_segment_count() == 1; };
    // Discovery needs a moment before there is a topic to record.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!recording() && std::chrono::steady_clock::now() < until)
    {
        ui_[0]->cmd_registry.execute("ros.toggle_recording");
        pass(0);
        if (!recording())
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ASSERT_TRUE(recording());
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.toggle_recording"));
    pass(0);
    EXPECT_FALSE(recording());
    int bags = 0;
    for (const auto& entry : fs::directory_iterator(home))
        bags += entry.path().filename().string().rfind("rosbag2_", 0) == 0;
    EXPECT_EQ(bags, 1);
    EXPECT_EQ(loader.status()[0].problem, "");
    setenv("HOME", keep.c_str(), 1);
    fs::remove_all(home);
}

// Switched off, nobody would see the recording or could stop it.
TEST_F(RosPluginTest, SwitchingOffEndsTheRecording)
{
    namespace fs        = std::filesystem;
    const fs::path home = fs::temp_directory_path() / "spectra_plugin_record_off_home";
    fs::remove_all(home);
    fs::create_directories(home);
    const char*       old_home = std::getenv("HOME");
    const std::string keep     = old_home ? old_home : "";
    setenv("HOME", home.c_str(), 1);

    auto                node = rclcpp::Node::make_shared("ros_plugin_record_off_pub");
    auto                pub  = node->create_publisher<std_msgs::msg::Float64>("/ros_record/b", 10);
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    auto recording   = [&] { return ui_[0]->app_shell->status_bar().plugin_segment_count() == 1; };
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!recording() && std::chrono::steady_clock::now() < until)
    {
        ui_[0]->cmd_registry.execute("ros.toggle_recording");
        pass(0);
        if (!recording())
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ASSERT_TRUE(recording());
    ASSERT_TRUE(loader.set_enabled("ROS 2", false));
    // A bag gets its metadata when it is closed, after its last messages are written.
    int closed = 0;
    for (int i = 0; i < 500 && closed == 0; ++i)
    {
        for (const auto& entry : fs::directory_iterator(home))
            closed += fs::exists(entry.path() / "metadata.yaml");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(closed, 1);
    ASSERT_TRUE(loader.set_enabled("ROS 2", true));
    pass(0);
    EXPECT_FALSE(recording());
    setenv("HOME", keep.c_str(), 1);
    fs::remove_all(home);
}

TEST_F(RosPluginTest, MissingStartBagIsReported)
{
    host_.args = std::vector<std::string>{"/nowhere/run.db3"};
    load().attach_window(window(0));
    for (int i = 0; i < 1000 && errors(0).empty(); ++i)
    {
        pass(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(errors(0).size(), 1u);
    EXPECT_EQ(errors(0)[0].title, "Could not open the bag");
}

// A bag on a slow disk: the window goes on, says what it does and can stop it.
TEST_F(RosPluginTest, ASlowBagDoesNotHoldTheWindow)
{
    if (!ros_reads_mcap())
        GTEST_SKIP() << "rosbag2_storage_mcap is not installed";
    SlowFile slow((std::filesystem::temp_directory_path() / "spectra_plugin_slow.mcap").string());
    ASSERT_TRUE(slow.ok());
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    pass(0);
    const ui::shell::MenuAction* close =
        find_menu_item(ui_[0]->app_shell->menu_bar().menu("ROS").items(), "ros.close_bag");
    ASSERT_NE(close, nullptr);
    EXPECT_FALSE(close->enabled());

    std::thread later(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::seconds(3));
            slow.release();
        });
    const auto start = std::chrono::steady_clock::now();
    host_.files_.open(1, slow.path());
    pass(0);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
    EXPECT_EQ(ui_[0]->app_shell->status_bar().plugin_segment_count(), 1u);
    EXPECT_TRUE(close->enabled());
    // After a moment the panel comes that has a button to stop it.
    EXPECT_FALSE(ui_[0]->app_shell->panel_visible("ros.bag_playback"));
    for (int i = 0; i < 400 && !ui_[0]->app_shell->panel_visible("ros.bag_playback"); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        pass(0);
    }
    EXPECT_TRUE(ui_[0]->app_shell->panel_visible("ros.bag_playback"));
    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.close_bag"));   // stops it
    pass(0);
    EXPECT_FALSE(close->enabled());
    EXPECT_EQ(ui_[0]->app_shell->status_bar().plugin_segment_count(), 0u);
    later.join();
    EXPECT_EQ(loader.status()[0].problem, "");
}

TEST_F(RosPluginTest, CloseBagCommandClosesIt)
{
    const auto bag = float64_test_bag::write("plugin_close", "/b/x", {1, 2});
    ASSERT_FALSE(bag.storage.empty());
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    host_.files_.open(1, bag.storage);
    ASSERT_TRUE(opens(0, bag.storage));
    const ui::shell::MenuAction* close =
        find_menu_item(ui_[0]->app_shell->menu_bar().menu("ROS").items(), "ros.close_bag");
    ASSERT_NE(close, nullptr);
    ASSERT_TRUE(close->enabled());

    EXPECT_TRUE(ui_[0]->cmd_registry.execute("ros.close_bag"));
    EXPECT_FALSE(close->enabled());
    // Detaching and shutting down with a bag closed (and with one open, in
    // the test above) reports nothing.
    loader.shutdown();
    EXPECT_EQ(loader.status()[0].problem, "");
}

#endif   // SPECTRA_ROS2_BAG

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    // A test must never open a native file dialog.
    spectra::set_native_dialogs_enabled(false);
    // As the app would have it when another component started ROS: no signal
    // handlers, so Ctrl+C still ends the process.
    rclcpp::init(0, nullptr, rclcpp::InitOptions(), rclcpp::SignalHandlerOptions::None);
    const int rc = RUN_ALL_TESTS();
    rclcpp::shutdown();
    return rc;
}
