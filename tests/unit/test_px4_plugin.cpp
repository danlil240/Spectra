// The PX4 plugin library, loaded the way spectra and spectra-window load it:
// from its manifest, into an executable that exports Spectra's symbols and
// links no PX4 code.

#include <gtest/gtest.h>

#include <spectra/figure_registry.hpp>

#include <memory>
#include <string>

#include "render/backend.hpp"
#include "render/renderer.hpp"
#include "spectra/build_id.hpp"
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
#include "ui/logs/log_browser_panel.hpp"
#include "adapters/data_source_registry.hpp"

using namespace spectra;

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
    std::string_view         build_id() const override { return build_id_; }
    void                     request_redraw(const char*) override { ++redraws; }

    std::string             build_id_ = SPECTRA_BUILD_ID;
    int                     redraws   = 0;
    logs::LogReaderRegistry log_readers_;
    DataSourceRegistry      data_sources_;
    FileOpenHandlers        files_;
};

class Px4PluginTest : public ::testing::Test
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

    NativePluginLoader& load()
    {
        loader_ = std::make_unique<NativePluginLoader>(host_);
        const auto m =
            load_native_plugin_manifest(SPECTRA_TEST_PX4_PLUGIN_DIR "/spectra_px4.plugin.json");
        EXPECT_TRUE(m.has_value());
        if (m)
        {
            EXPECT_TRUE(m->window_agent);
            loader_->load({*m}, [](const char*) -> const char* { return nullptr; });
        }
        return *loader_;
    }

    // Panel, command and data source the plugin adds to a window.
    static int px4_items(WindowUIContext& ui)
    {
        return (ui.app_shell->panels().find("px4.mavlink") != nullptr)
               + (ui.cmd_registry.find("panel.toggle_mavlink") != nullptr)
               + (ui.data_sidebar.model().find_provider("mavlink") != nullptr);
    }

    NullBackend                         backend_;
    ui::ThemeManager                    theme_mgr_;
    FigureRegistry                      registry_;
    std::unique_ptr<Renderer>           renderer_;
    std::unique_ptr<SessionRuntime>     session_;
    std::unique_ptr<WindowUIContext>    ui_[3];
    std::unique_ptr<WindowHost>         hosts_[3];
    Figure*                             active_figure_    = nullptr;
    FigureId                            active_figure_id_ = INVALID_FIGURE_ID;
    TestHost                            host_;
    std::unique_ptr<NativePluginLoader> loader_;
};

}   // namespace

TEST_F(Px4PluginTest, LoadsAndExtendsEveryWindow)
{
    NativePluginLoader& loader = load();
    ASSERT_EQ(loader.loaded_count(), 1u) << loader.status()[0].reason;
    EXPECT_EQ(plugins_panel_native_rows(loader.status())[0], "PX4 — loaded");
    loader.attach_window(window(0));
    loader.attach_window(window(1));
    EXPECT_EQ(px4_items(*ui_[0]), 3);
    EXPECT_EQ(px4_items(*ui_[1]), 3);

    loader.detach_window(*hosts_[0]);
    EXPECT_EQ(px4_items(*ui_[0]), 0);
    EXPECT_EQ(px4_items(*ui_[1]), 3);
    loader.shutdown();
    EXPECT_EQ(px4_items(*ui_[1]), 0);
}

TEST_F(Px4PluginTest, ShowsAFlightLog)
{
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    ui::logs::LogBrowserPanel* logs = hosts_[0]->log_browser();
    ASSERT_NE(logs, nullptr);
    ASSERT_TRUE(logs->open_file(SPECTRA_SOURCE_DIR "/tests/data/ulog/px4_fixture.ulg"))
        << logs->status();
    EXPECT_NE(logs->file_view(logs->files()[0].id), nullptr);
    EXPECT_EQ(logs->status().find("spectra-px4"), std::string::npos) << logs->status();

    // Switched off in the Plugins panel: the plain field list is back.
    ASSERT_TRUE(loader.set_enabled("PX4", false));
    EXPECT_EQ(logs->file_view(logs->files()[0].id), nullptr);
    EXPECT_EQ(loader.status()[0].problem, "");
}

// The plugin's exceptions stay in it: a second registration of its panel and
// command must not end the program.
TEST_F(Px4PluginTest, AttachingTwiceIsHarmless)
{
    NativePluginLoader& loader = load();
    WindowHost&         w      = window(0);
    loader.attach_window(w);
    loader.attach_window(w);
    EXPECT_EQ(px4_items(*ui_[0]), 3);
}
