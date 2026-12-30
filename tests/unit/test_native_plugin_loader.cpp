// Native plugin loader: loading a same-build plugin from its manifest,
// attaching it to every window, detaching and shutting down, and the reasons
// a plugin is not loaded.  Linux only (native plugins are).

#include <gtest/gtest.h>

#include <dlfcn.h>
#include <spectra/figure_registry.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "render/backend.hpp"
#include "render/renderer.hpp"
#include "spectra/build_id.hpp"
#include "ui/app/app_native_plugin_host.hpp"
#include "ui/app/file_open_handlers.hpp"
#include "ui/app/session_runtime.hpp"
#include "ui/app/window_host.hpp"
#include "ui/app/window_runtime.hpp"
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
#include "io/logs/log_reader_registry.hpp"
#include "ui/window/window_manager.hpp"
#include "ui/workspace/plugin_api.hpp"
#include "adapters/data_source_registry.hpp"

namespace fs = std::filesystem;
using namespace spectra;

#ifndef SPECTRA_TEST_NATIVE_PLUGIN_DIR
    #error "SPECTRA_TEST_NATIVE_PLUGIN_DIR must name the mock native plugin directory"
#endif

namespace
{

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

class TestHost final : public NativePluginHost
{
   public:
    logs::LogReaderRegistry&                log_readers() override { return log_readers_; }
    DataSourceRegistry&                     data_sources() override { return data_sources_; }
    FileOpenHandlers&                       file_open_handlers() override { return files_; }
    std::string                             config_dir() const override { return "/tmp"; }
    std::string_view                        build_id() const override { return build_id_; }
    void                                    request_redraw(const char*) override { ++redraws; }
    std::optional<std::vector<std::string>> launch_args(std::string_view name) const override
    {
        if (started_for.empty() || name != started_for)
            return std::nullopt;
        return std::vector<std::string>{};
    }

    std::string             build_id_ = SPECTRA_BUILD_ID;
    int                     redraws   = 0;
    std::string             started_for;   // --addon NAME
    logs::LogReaderRegistry log_readers_;
    DataSourceRegistry      data_sources_;
    FileOpenHandlers        files_;
};

std::string plugin_dir()
{
    return SPECTRA_TEST_NATIVE_PLUGIN_DIR;
}

int counter(const char* name)
{
    void* h = dlopen((plugin_dir() + "/libmock_native_plugin.so").c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (!h)
        return -1;
    auto fn  = reinterpret_cast<int (*)()>(dlsym(h, name));
    int  out = fn ? fn() : -1;
    dlclose(h);   // drops only the reference RTLD_NOLOAD took
    return out;
}

EnvLookup no_env()
{
    return [](const char*) -> const char* { return nullptr; };
}

class NativeLoaderTest : public ::testing::Test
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

    NativePluginManifest mock_manifest(const std::string& file = "mock.plugin.json")
    {
        auto m = load_native_plugin_manifest(plugin_dir() + "/" + file);
        EXPECT_TRUE(m.has_value()) << file;
        return m ? *m : NativePluginManifest{};
    }

    // What the mock plugin adds to a window, all present or all absent.
    static int mock_items(WindowUIContext& ui)
    {
        int n = 0;
        n += ui.app_shell->panels().find("mock.panel") != nullptr;
        n += ui.app_shell->menu_bar().has_menu("Mock");
        n += ui.cmd_registry.find("mock.hello") != nullptr;
        n += ui.data_sidebar.model().find_provider("mock") != nullptr;
        int scene = 0;
        ui.imgui_ui->for_each_scene_render_callback([&](const auto&) { ++scene; });
        n += scene;
        return n;
    }

    NullBackend                      backend_;
    ui::ThemeManager                 theme_mgr_;
    FigureRegistry                   registry_;
    std::unique_ptr<Renderer>        renderer_;
    std::unique_ptr<SessionRuntime>  session_;
    std::unique_ptr<WindowUIContext> ui_[3];
    std::unique_ptr<WindowHost>      hosts_[3];
    Figure*                          active_figure_    = nullptr;
    FigureId                         active_figure_id_ = INVALID_FIGURE_ID;
    TestHost                         host_;
};

}   // namespace

TEST_F(NativeLoaderTest, LoadsAndAttachesToExistingWindows)
{
    WindowHost&        a = window(0);
    NativePluginLoader loader(host_);
    loader.attach_window(a);
    loader.load({mock_manifest()}, no_env());

    ASSERT_EQ(loader.loaded_count(), 1u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_TRUE(st[0].loaded) << st[0].reason;
    EXPECT_EQ(mock_items(*ui_[0]), 5);
}

namespace
{
class IdlePlugin final : public NativePlugin
{
   public:
    void attach_window(WindowHost&) override {}
    void detach_window(WindowHost&) override {}
    void shutdown() override {}
};
}   // namespace

// An add-on linked into the program and also installed as a library runs once.
TEST_F(NativeLoaderTest, BuiltInPluginIsNotLoadedAgain)
{
    NativePluginLoader loader(host_);
    loader.load_builtin({{"mock", [](NativePluginHost&) -> NativePluginCreateResult {
                              return {std::make_unique<IdlePlugin>(), {}};
                          }}});
    ASSERT_EQ(loader.loaded_count(), 1u);
    loader.attach_window(window(0));
    loader.load({mock_manifest()}, no_env());
    EXPECT_EQ(loader.loaded_count(), 1u);
    EXPECT_TRUE(loader.status().empty());
    EXPECT_EQ(mock_items(*ui_[0]), 0);
}

TEST_F(NativeLoaderTest, WindowCreatedLaterIsAttached)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    EXPECT_EQ(mock_items(*ui_[0]), 5);
    EXPECT_EQ(mock_items(*ui_[1]), 5);
}

TEST_F(NativeLoaderTest, DetachRemovesEverythingFromThatWindowOnly)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    loader.attach_window(window(0));
    loader.attach_window(window(1));

    loader.detach_window(*hosts_[0]);
    EXPECT_EQ(mock_items(*ui_[0]), 0);
    EXPECT_EQ(mock_items(*ui_[1]), 5);
    // Its background tick is gone too: nothing left to run.
    EXPECT_FALSE(WindowRuntime::background_tick(*ui_[0], nullptr));
}

TEST_F(NativeLoaderTest, ShutdownDetachesAllWindowsThenShutsDown)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    const int detached = counter("mock_native_detach_count");
    const int shut     = counter("mock_native_shutdown_count");

    loader.shutdown();
    EXPECT_EQ(counter("mock_native_detach_count"), detached + 2);
    EXPECT_EQ(counter("mock_native_shutdown_count"), shut + 1);
    EXPECT_EQ(mock_items(*ui_[0]), 0);
    EXPECT_EQ(mock_items(*ui_[1]), 0);

    loader.shutdown();   // idempotent
    EXPECT_EQ(counter("mock_native_shutdown_count"), shut + 1);
}

TEST_F(NativeLoaderTest, NoDlcloseLibraryStaysMapped)
{
    {
        NativePluginLoader loader(host_);
        loader.load({mock_manifest()}, no_env());
        ASSERT_EQ(loader.loaded_count(), 1u);
    }
    void* h = dlopen((plugin_dir() + "/libmock_native_plugin.so").c_str(), RTLD_NOW | RTLD_NOLOAD);
    EXPECT_NE(h, nullptr);
    if (h)
        dlclose(h);
}

TEST_F(NativeLoaderTest, FileHandlerReachesPlugin)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    const int before = counter("mock_native_file_count");
    EXPECT_TRUE(host_.files_.open(1, "/data/thing.mockext"));
    EXPECT_EQ(counter("mock_native_file_count"), before + 1);
    loader.shutdown();
    EXPECT_FALSE(host_.files_.handles("/data/thing.mockext"));
}

TEST_F(NativeLoaderTest, UnresolvedSymbolIsAReason)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest("mock_bad.plugin.json")}, no_env());
    EXPECT_EQ(loader.loaded_count(), 0u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_FALSE(st[0].loaded);
    EXPECT_EQ(st[0].reason.rfind("could not load:", 0), 0u) << st[0].reason;
}

TEST_F(NativeLoaderTest, WrongBuildIdNeverDlopens)
{
    host_.build_id_ = "another build";
    NativePluginLoader loader(host_);
    loader.load({mock_manifest("mock_other.plugin.json")}, no_env());
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_EQ(st[0].reason, "built for another Spectra build");
    void* h = dlopen((plugin_dir() + "/libmock_native_other.so").c_str(), RTLD_NOW | RTLD_NOLOAD);
    EXPECT_EQ(h, nullptr);
}

// A plugin that throws never takes the app down: it is dropped with a reason.
TEST_F(NativeLoaderTest, ThrowFromCreateIsAReason)
{
#ifdef SPECTRA_TEST_STATIC_CXX_RUNTIME
    GTEST_SKIP() << "static C++ runtime: exceptions cannot cross into the executable";
#endif
    NativePluginLoader loader(host_);
    loader.load({mock_manifest("mock_throw_create.plugin.json")}, no_env());
    EXPECT_EQ(loader.loaded_count(), 0u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_FALSE(st[0].loaded);
    EXPECT_EQ(st[0].reason, "plugin refused to start: no ROS 2 daemon");
}

TEST_F(NativeLoaderTest, ThrowFromAttachAtLoadDropsOnlyThatPlugin)
{
#ifdef SPECTRA_TEST_STATIC_CXX_RUNTIME
    GTEST_SKIP() << "static C++ runtime: exceptions cannot cross into the executable";
#endif
    NativePluginLoader loader(host_);
    loader.attach_window(window(0));
    loader.load({mock_manifest("mock_throw.plugin.json"), mock_manifest()}, no_env());

    EXPECT_EQ(loader.loaded_count(), 1u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 2u);
    EXPECT_FALSE(st[0].loaded);
    EXPECT_EQ(st[0].reason, "plugin failed: attach failed");
    EXPECT_TRUE(st[1].loaded) << st[1].reason;
    EXPECT_EQ(mock_items(*ui_[0]), 5);

    loader.attach_window(window(1));
    EXPECT_EQ(mock_items(*ui_[1]), 5);
    loader.shutdown();
    EXPECT_EQ(mock_items(*ui_[0]), 0);
}

TEST_F(NativeLoaderTest, ThrowFromAttachLaterDropsThePlugin)
{
#ifdef SPECTRA_TEST_STATIC_CXX_RUNTIME
    GTEST_SKIP() << "static C++ runtime: exceptions cannot cross into the executable";
#endif
    NativePluginLoader loader(host_);
    loader.load({mock_manifest("mock_throw.plugin.json")}, no_env());
    ASSERT_EQ(loader.loaded_count(), 1u);

    loader.attach_window(window(0));
    EXPECT_EQ(loader.loaded_count(), 0u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_FALSE(st[0].loaded);
    EXPECT_EQ(st[0].reason, "plugin failed: attach failed");
    loader.detach_window(*hosts_[0]);
    loader.shutdown();
}

// ─── Disable switch, status line, canvas drop targets ───────────────────────

TEST_F(NativeLoaderTest, DisabledAtStartNeverDlopens)
{
    NativePluginLoader loader(host_);
    loader.set_disabled_names({"mock_other"});
    loader.load({mock_manifest("mock_other.plugin.json")}, no_env());
    EXPECT_EQ(loader.loaded_count(), 0u);
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_FALSE(st[0].loaded);
    EXPECT_FALSE(st[0].enabled);
    EXPECT_EQ(st[0].reason, "disabled in the Plugins panel");
    void* h = dlopen((plugin_dir() + "/libmock_native_other.so").c_str(), RTLD_NOW | RTLD_NOLOAD);
    EXPECT_EQ(h, nullptr);
}

TEST_F(NativeLoaderTest, DisableDetachesEverywhereAndStopsAttaching)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    const int detached = counter("mock_native_detach_count");

    ASSERT_TRUE(loader.set_enabled("mock", false));
    EXPECT_EQ(mock_items(*ui_[0]), 0);
    EXPECT_EQ(mock_items(*ui_[1]), 0);
    auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_TRUE(st[0].loaded);
    EXPECT_FALSE(st[0].enabled);
    EXPECT_EQ(st[0].reason, "disabled (fully unloaded on the next start)");

    loader.attach_window(window(2));
    EXPECT_EQ(mock_items(*ui_[2]), 0);

    ASSERT_TRUE(loader.set_enabled("mock", true));
    EXPECT_EQ(mock_items(*ui_[0]), 5);
    EXPECT_EQ(mock_items(*ui_[1]), 5);
    EXPECT_EQ(mock_items(*ui_[2]), 5);
    st = loader.status();
    EXPECT_TRUE(st[0].enabled);
    EXPECT_EQ(st[0].reason, "");

    loader.shutdown();
    // Two detaches on disable, three at shutdown.
    EXPECT_EQ(counter("mock_native_detach_count"), detached + 5);
    EXPECT_FALSE(loader.set_enabled("no such plugin", true));
}

// The Plugins panel flips the switch inside a frame: nothing is detached
// (no panel destroyed) until the app applies it between frames.
TEST_F(NativeLoaderTest, RequestedSwitchWaitsForTheNextFrame)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    loader.attach_window(window(0));
    ASSERT_EQ(mock_items(*ui_[0]), 5);

    EXPECT_FALSE(loader.request_enabled("no such plugin", false));
    EXPECT_FALSE(loader.has_requested_switches());
    ASSERT_TRUE(loader.request_enabled("mock", false));
    EXPECT_TRUE(loader.has_requested_switches());
    EXPECT_EQ(mock_items(*ui_[0]), 5);   // still drawn this frame
    EXPECT_TRUE(loader.status()[0].enabled);

    const auto applied = loader.apply_requested_switches();
    ASSERT_EQ(applied.size(), 1u);
    EXPECT_EQ(applied[0].first, "mock");
    EXPECT_FALSE(applied[0].second);
    EXPECT_FALSE(loader.has_requested_switches());
    EXPECT_EQ(mock_items(*ui_[0]), 0);
    EXPECT_FALSE(loader.status()[0].enabled);

    ASSERT_TRUE(loader.request_enabled("mock", true));
    loader.apply_requested_switches();
    EXPECT_EQ(mock_items(*ui_[0]), 5);
}

TEST_F(NativeLoaderTest, EnabledAfterStartAsksForRestart)
{
    NativePluginLoader loader(host_);
    loader.set_disabled_names({"mock_other"});
    loader.load({mock_manifest("mock_other.plugin.json")}, no_env());
    ASSERT_TRUE(loader.set_enabled("mock_other", true));
    const auto st = loader.status();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_TRUE(st[0].enabled);
    EXPECT_FALSE(st[0].loaded);
    EXPECT_EQ(st[0].reason, "enabled: restart Spectra to load it");
}

// An add-on for a few users (PX4): being installed is not enough, the user
// switches it on.
TEST_F(NativeLoaderTest, OptInPluginWaitsForTheUser)
{
    NativePluginManifest m = mock_manifest("mock_other.plugin.json");
    m.opt_in               = true;
    NativePluginLoader loader(host_);
    loader.load({m}, no_env());
    EXPECT_EQ(loader.loaded_count(), 0u);
    ASSERT_EQ(loader.status().size(), 1u);
    EXPECT_FALSE(loader.status()[0].enabled);
    EXPECT_EQ(loader.status()[0].reason, "off: check to add it to Spectra");
    void* h = dlopen((plugin_dir() + "/libmock_native_other.so").c_str(), RTLD_NOW | RTLD_NOLOAD);
    EXPECT_EQ(h, nullptr);

    ASSERT_TRUE(loader.set_enabled("mock_other", true));
    EXPECT_EQ(loader.status()[0].reason, "enabled: restart Spectra to load it");
}

TEST_F(NativeLoaderTest, OptInPluginRunsOnceSwitchedOn)
{
    NativePluginManifest m = mock_manifest();
    m.opt_in               = true;
    NativePluginLoader loader(host_);
    loader.set_enabled_names({"mock"});
    loader.load({m}, no_env());
    EXPECT_EQ(loader.loaded_count(), 1u);
    EXPECT_TRUE(loader.status()[0].enabled);
}

// spectra --addon NAME: for this run, whatever the switch says.
TEST_F(NativeLoaderTest, ThePluginSpectraWasStartedForIsOn)
{
    NativePluginManifest m = mock_manifest();
    m.opt_in               = true;
    host_.started_for      = "mock";
    NativePluginLoader loader(host_);
    loader.set_disabled_names({"mock"});
    loader.load({m}, no_env());
    EXPECT_EQ(loader.loaded_count(), 1u);
    EXPECT_TRUE(loader.status()[0].enabled);
}

// spectra --export: a layout made with the add-on keeps its curves, whether the
// add-on was never switched on or switched off again.
TEST_F(NativeLoaderTest, WithoutAWindowOptInPluginsNeedNoSwitch)
{
    const BuiltinNativePlugin builtin{"built in",
                                      [](NativePluginHost&) -> NativePluginCreateResult
                                      { return {std::make_unique<IdlePlugin>(), {}}; },
                                      true};
    NativePluginManifest      m = mock_manifest();
    for (const bool opt_in : {true, false})
    {
        m.opt_in = opt_in;
        NativePluginLoader loader(host_);
        loader.set_disabled_names({"mock", "built in"});
        loader.use_all_opt_in();
        loader.load_builtin({builtin});
        loader.load({m}, no_env());
        // Another plugin that the user switched off stays off.
        EXPECT_EQ(loader.loaded_count(), opt_in ? 2u : 1u);
    }
}

// The same for one compiled into the program (Windows, macOS, Python wheels):
// it is listed, so that it can be switched on.
TEST_F(NativeLoaderTest, OptInBuiltInPluginWaitsForTheUser)
{
    const BuiltinNativePlugin builtin{"mock",
                                      [](NativePluginHost&) -> NativePluginCreateResult
                                      { return {std::make_unique<IdlePlugin>(), {}}; },
                                      true};
    NativePluginLoader        off(host_);
    off.load_builtin({builtin});
    EXPECT_EQ(off.loaded_count(), 0u);
    ASSERT_EQ(off.status().size(), 1u);
    EXPECT_FALSE(off.status()[0].enabled);
    // Nor does the library of the same name run in its place.
    off.load({mock_manifest()}, no_env());
    EXPECT_EQ(off.loaded_count(), 0u);
    EXPECT_EQ(off.status().size(), 1u);
    EXPECT_TRUE(off.request_enabled("mock", true));

    NativePluginLoader on(host_);
    on.set_enabled_names({"mock"});
    on.load_builtin({builtin});
    EXPECT_EQ(on.loaded_count(), 1u);
    ASSERT_EQ(on.status().size(), 1u);
    EXPECT_TRUE(on.status()[0].loaded);
    EXPECT_TRUE(on.status()[0].enabled);
    EXPECT_TRUE(on.set_enabled("mock", false));
    EXPECT_FALSE(on.status()[0].enabled);

    host_.started_for = "mock";
    NativePluginLoader started(host_);
    started.load_builtin({builtin});
    EXPECT_EQ(started.loaded_count(), 1u);
}

// One compiled in that cannot start leaves its place to the library, and the list
// has one row for the two.
TEST_F(NativeLoaderTest, TheLibraryRunsWhenTheBuiltInPluginDoesNotStart)
{
    for (const bool opt_in : {false, true})
    {
        const BuiltinNativePlugin builtin{"mock",
                                          [](NativePluginHost&) -> NativePluginCreateResult
                                          { return {nullptr, "no"}; },
                                          opt_in};
        NativePluginLoader        loader(host_);
        loader.set_enabled_names({"mock"});
        loader.load_builtin({builtin});
        EXPECT_EQ(loader.status().size(), opt_in ? 1u : 0u);
        loader.load({mock_manifest()}, no_env());
        EXPECT_EQ(loader.loaded_count(), 1u);
        ASSERT_EQ(loader.status().size(), 1u);
        EXPECT_TRUE(loader.status()[0].loaded);
        EXPECT_EQ(loader.status()[0].reason, "");
        EXPECT_FALSE(loader.status()[0].path.empty());
        // The switch is that of the library.
        EXPECT_TRUE(loader.set_enabled("mock", false));
        EXPECT_FALSE(loader.status()[0].enabled);
    }
}

TEST_F(NativeLoaderTest, ProblemShowsInTheRow)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    void* h = dlopen((plugin_dir() + "/libmock_native_plugin.so").c_str(), RTLD_NOW | RTLD_NOLOAD);
    ASSERT_NE(h, nullptr);
    auto set_problem = reinterpret_cast<void (*)(const char*)>(dlsym(h, "mock_native_set_problem"));
    ASSERT_NE(set_problem, nullptr);
    set_problem("rclcpp died");
    const auto rows = plugins_panel_native_rows(loader.status());
    set_problem("");
    dlclose(h);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0], "mock — loaded, but: rclcpp died");
}

TEST_F(NativeLoaderTest, CanvasDropTargetsAreRemovedOnDetach)
{
    NativePluginLoader loader(host_);
    loader.load({mock_manifest()}, no_env());
    loader.attach_window(window(0));
    EXPECT_EQ(ui_[0]->imgui_ui->canvas_drop_target_count(), 1u);
    loader.detach_window(*hosts_[0]);
    EXPECT_EQ(ui_[0]->imgui_ui->canvas_drop_target_count(), 0u);
}

// What an add-on started as an application (`spectra --addon NAME`) uses.
TEST_F(NativeLoaderTest, AWindowTakesTheIdentityOfItsAddon)
{
    WindowHost& w = window(0);
    EXPECT_EQ(WindowManager::os_title(*ui_[0]).find("Spectra PX4"), std::string::npos);
    std::string log = "flight.ulg";
    w.set_app_identity("Spectra PX4", [&log] { return log; });
    EXPECT_EQ(WindowManager::os_title(*ui_[0]), "flight.ulg \xE2\x80\x94 Spectra PX4");
    log.clear();
    EXPECT_EQ(WindowManager::os_title(*ui_[0]), "Spectra PX4");
    w.set_app_identity("", {});
    EXPECT_EQ(WindowManager::os_title(*ui_[0]).find("Spectra PX4"), std::string::npos);

    ui::shell::StatusBar& bar = ui_[0]->app_shell->status_bar();
    const uint64_t        id  = w.add_status_segment([] {});
    bar.clear();   // what every frame does with the core segments
    EXPECT_EQ(bar.plugin_segment_count(), 1u);
    w.remove_status_segment(id);
    EXPECT_EQ(bar.plugin_segment_count(), 0u);

    EXPECT_EQ(&w.toasts(), &ui_[0]->toasts);
    EXPECT_EQ(&w.undo(), &ui_[0]->undo_mgr);
    EXPECT_EQ(&w.axis_links(), &ui_[0]->axis_link_mgr);
}

TEST(AppNativePluginHost, LaunchArgsReachOnlyTheirAddon)
{
    logs::LogReaderRegistry logs;
    DataSourceRegistry      sources;
    FileOpenHandlers        files;
    AppNativePluginHost     host(logs, sources, files, {});
    EXPECT_FALSE(host.launch_args("PX4").has_value());
    host.set_launch_args({"px4", "--connect", "udp:14550"});
    EXPECT_EQ(host.launch_args("PX4"), (std::vector<std::string>{"--connect", "udp:14550"}));
    EXPECT_FALSE(host.launch_args("ROS 2").has_value());
}
