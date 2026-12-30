// The PX4 plugin library, loaded the way spectra and spectra-window load it:
// from its manifest, into an executable that exports Spectra's symbols and
// links no PX4 code.

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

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
#include "ulog_builder.hpp"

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
    logs::LogReaderRegistry&                log_readers() override { return log_readers_; }
    DataSourceRegistry&                     data_sources() override { return data_sources_; }
    FileOpenHandlers&                       file_open_handlers() override { return files_; }
    std::string                             config_dir() const override { return config_dir_; }
    std::string_view                        build_id() const override { return build_id_; }
    void                                    request_redraw(const char*) override { ++redraws; }
    std::optional<std::vector<std::string>> launch_args(std::string_view name) const override
    {
        return name == "PX4" ? args_ : std::nullopt;
    }

    std::string                             build_id_ = SPECTRA_BUILD_ID;
    std::string                             config_dir_;
    int                                     redraws = 0;
    std::optional<std::vector<std::string>> args_;
    logs::LogReaderRegistry                 log_readers_;
    DataSourceRegistry                      data_sources_;
    FileOpenHandlers                        files_;
};

class Px4PluginTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        // Its own folder: another run of this test may be at work on the same machine.
        dir_ = std::filesystem::temp_directory_path()
               / (std::string("spectra_px4_plugin_")
                  + ::testing::UnitTest::GetInstance()->current_test_info()->name() + "_"
                  + std::to_string(std::random_device{}()));
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
        host_.config_dir_ = dir_.string();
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
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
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
    NativePluginLoader& load(bool switched_on = true)
    {
        loader_ = std::make_unique<NativePluginLoader>(host_);
        if (switched_on)
            loader_->set_enabled_names({"PX4"});
        const auto m =
            load_native_plugin_manifest(SPECTRA_TEST_PX4_PLUGIN_DIR "/spectra_px4.plugin.json");
        EXPECT_TRUE(m.has_value());
        if (m)
        {
            EXPECT_TRUE(m->window_agent);
            EXPECT_TRUE(m->log_fields);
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

    // What the app wires to a window's Log Browser: figures for its presets and
    // File > Open.
    void wire_files(int i)
    {
        ui::logs::LogBrowserPanel& logs = ui_[i]->log_browser_panel;
        logs.set_figure_factory(
            [this, i](const std::string& title) -> Figure*
            {
                figure_titles_.push_back(title);
                const FigureId id = ui_[i]->fig_mgr->create_figure(FigureConfig{});
                ui_[i]->fig_mgr->set_title(id, title);
                return registry_.get(id);
            });
        using State          = ui::logs::LogBrowserPanel::OpenState;
        ui_[i]->open_file_fn = [&logs](const std::string& path)
        { return logs.open(path) != State::Failed; };
        if (read_in_background_)
            logs.set_background_bytes(0);
    }

    // A second flight: the fixture under another name.
    std::string second_log()
    {
        const auto copy = dir_ / "second.ulg";
        std::filesystem::copy_file(kLog, copy, std::filesystem::copy_options::overwrite_existing);
        return copy.string();
    }

    std::string session_text() const
    {
        std::ifstream f(dir_ / "px4_session.json");
        return {std::istreambuf_iterator<char>(f), {}};
    }

    // The session as written once the plugin has looked at it again.
    std::string saved_session(int i = 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        ui_[i]->run_background_ticks();
        return session_text();
    }

    // Ends the program and starts it again with `args`; the window is new too.
    WindowHost& restart(std::vector<std::string> args)
    {
        if (loader_)
            loader_->shutdown();
        loader_.reset();
        hosts_[0].reset();
        ui_[0].reset();
        figure_titles_.clear();
        host_.args_   = std::move(args);
        WindowHost& w = window(0);
        wire_files(0);
        load().attach_window(w);
        ui_[0]->run_background_ticks();
        return w;
    }

    static constexpr const char* kLog = SPECTRA_SOURCE_DIR "/tests/data/ulog/px4_fixture.ulg";

    std::filesystem::path               dir_;
    std::vector<std::string>            figure_titles_;
    bool                                read_in_background_ = false;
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

// Installing spectra-px4 changes nothing in Spectra itself.
TEST_F(Px4PluginTest, SpectraHasNothingOfPx4UntilItIsSwitchedOn)
{
    NativePluginLoader& loader = load(/*switched_on=*/false);
    loader.attach_window(window(0));
    EXPECT_EQ(loader.loaded_count(), 0u);
    EXPECT_EQ(px4_items(*ui_[0]), 0);
    EXPECT_EQ(plugins_panel_native_rows(loader.status())[0],
              "PX4 — off: check to add it to Spectra");
}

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

// `spectra --export` has no window: only the fields that the plugin computes.
TEST_F(Px4PluginTest, GivesItsFieldsWithoutAWindow)
{
    NativePluginLoader&       loader = load();
    ui::logs::LogBrowserPanel logs;
    const auto                fields = loader.log_fields(logs);
    ASSERT_NE(fields, nullptr);
    LineSeries roll;
    EXPECT_EQ(fields->bind_ulog("vehicle_attitude", "roll_deg", roll).message, "no ULog is open");

    const std::string second = second_log();
    ASSERT_TRUE(logs.open_file(second) && logs.open_file(kLog)) << logs.status();
    const auto bind = [&](const std::string& file)
    { return fields->bind_ulog_of(file, "vehicle_attitude", "roll_deg", roll); };
    EXPECT_EQ(bind("").status, BindingStatus::Bound);
    EXPECT_EQ(bind("").file, ui::logs::log_source(kLog));   // the one opened last
    EXPECT_EQ(bind(ui::logs::log_source(second)).file, ui::logs::log_source(second));
    EXPECT_EQ(bind("/gone.ulg").message, "gone.ulg is not open");
    EXPECT_EQ(roll.point_count(), 10u);

    ASSERT_TRUE(loader.set_enabled("PX4", false));
    EXPECT_EQ(loader.log_fields(logs), nullptr);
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

// spectra --addon PX4 flight.ulg --connect: the window opens the log, draws the
// usual plots, connects, and is named after the log.
TEST_F(Px4PluginTest, StartedForPx4ItOpensTheCommandLine)
{
    const std::string log      = SPECTRA_SOURCE_DIR "/tests/data/ulog/px4_fixture.ulg";
    host_.args_                = {{log, "--link", "udp://:0", "--window-s", "20", "--chunked"}};
    NativePluginLoader& loader = load();
    WindowHost&         w      = window(0);
    wire_files(0);
    loader.attach_window(w);
    EXPECT_EQ(ui_[0]->title_app_name, "Spectra PX4");
    ui_[0]->run_background_ticks();

    ui::logs::LogBrowserPanel* logs = w.log_browser();
    ASSERT_EQ(logs->files().size(), 1u);
    EXPECT_EQ(ui_[0]->title_document(), "px4_fixture.ulg");
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview"});
    ASSERT_TRUE(ui_[0]->app_shell->panels().find("px4.mavlink")->visible());
    // The logs are beside the plots, not over them.
    EXPECT_GT(ui_[0]->app_shell->panels().find("core.logs")->dock_share(), 0.0f);
    EXPECT_TRUE(ui_[0]->app_shell->wants_dock_space());

    // Only once, and each log the user opens later gets its plots too.
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_.size(), 1u);
    ASSERT_TRUE(logs->open_file(log));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_.size(), 2u);
    EXPECT_EQ(loader.status()[0].problem, "");

    loader.detach_window(w);
    EXPECT_EQ(ui_[0]->title_app_name, "Spectra");
}

// In a Spectra started for itself, a log opened in an empty window shows its usual plots; the
// figures of a window in use are left alone.
TEST_F(Px4PluginTest, InSpectraALogIsDrawnInAnEmptyWindow)
{
    NativePluginLoader& loader = load();
    WindowHost&         w      = window(0);
    wire_files(0);
    loader.attach_window(w);
    ASSERT_TRUE(w.open_path(kLog));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview"});
    EXPECT_EQ(ui_[0]->title_app_name, "Spectra");
    EXPECT_EQ(ui_[0]->app_shell->panels().find("core.logs")->dock_share(), 0.0f);

    ASSERT_FALSE(w.shown_figures().empty());
    ASSERT_TRUE(w.open_path(second_log()));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_.size(), 1u);
}

// The window of a Spectra started for itself has an empty figure from the start: the usual plots
// go into it.  A figure with something in it stays as it is.
TEST_F(Px4PluginTest, InSpectraALogIsDrawnInTheEmptyFigureOfTheWindow)
{
    for (const bool used : {false, true})
    {
        for (const FigureId id : registry_.all_ids())
            registry_.unregister_figure(id);
        loader_.reset();
        hosts_[0].reset();
        ui_[0].reset();
        figure_titles_.clear();
        NativePluginLoader& loader = load();
        WindowHost&         w      = window(0);
        wire_files(0);
        const FigureId id = w.figures().create_figure(FigureConfig{});
        w.figures().process_pending();
        ASSERT_EQ(w.shown_figures().size(), 1u);
        Figure& figure = *registry_.get(id);
        Axes&   ax     = figure.subplot(1, 1, 1);
        if (used)
            ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
        loader.attach_window(w);
        ASSERT_TRUE(w.open_path(kLog));
        ui_[0]->run_background_ticks();
        EXPECT_TRUE(figure_titles_.empty()) << "a second tab";
        EXPECT_EQ(figure.axes().size() > 1u, !used);
        EXPECT_EQ(w.figures().get_title(id) == "Flight Overview", !used);
    }
}

TEST_F(Px4PluginTest, ACommandLineItCannotReadIsReported)
{
    host_.args_                = {{"--link", "carrier-pigeon://x"}};
    NativePluginLoader& loader = load();
    loader.attach_window(window(0));
    ui_[0]->run_background_ticks();
    ASSERT_EQ(ui_[0]->toasts.size(), 1u);
    EXPECT_NE(ui_[0]->toasts.toasts()[0].detail.find("--link"), std::string::npos);
}

// spectra --addon PX4 a.ulg --compare b.ulg: both logs in one set of plots.
TEST_F(Px4PluginTest, ComparesTwoLogsFromTheCommandLine)
{
    WindowHost& w = restart({kLog, "--compare", second_log()});
    ASSERT_EQ(w.log_browser()->files().size(), 2u);
    EXPECT_EQ(ui_[0]->title_document(), "px4_fixture.ulg");
    ASSERT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview - px4_fixture.ulg"});
    const auto figures = registry_.all_ids();
    ASSERT_FALSE(figures.empty());
    size_t own = 0, compared = 0;
    for (const auto& ax : registry_.get(figures.back())->axes())
        for (const auto& s : ax->series())
            if (!s->is_reference_line())
                ++(s->label().rfind("B: ", 0) == 0 ? compared : own);
    EXPECT_GT(own, 0u);
    EXPECT_EQ(compared, own);   // the same flight twice
    EXPECT_EQ(loader_->status()[0].problem, "");
}

// Nothing went wrong when a log has none of the fields of the usual plots.
TEST_F(Px4PluginTest, ALogWithoutTheUsualFieldsOpensWithoutAnError)
{
    ULogBuilder builder;
    builder.add_format("my_topic:uint64_t timestamp;float a");
    builder.add_subscription(0, 1, "my_topic");
    const float v = 1.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    const std::string path = builder.write_to_file((dir_ / "custom.ulg").string());

    WindowHost& w = restart({path});
    ASSERT_EQ(w.log_browser()->files().size(), 1u);
    EXPECT_FALSE(w.log_browser()->status_is_error());
    EXPECT_EQ(w.log_browser()->status().rfind("Opened custom.ulg", 0), 0u)
        << w.log_browser()->status();
}

// Large logs are read while the window runs; the plots come when both are there.
TEST_F(Px4PluginTest, WaitsForLogsThatAreReadInTheBackground)
{
    read_in_background_       = true;
    const auto finish_reading = [this](WindowHost& w)
    {
        EXPECT_TRUE(w.log_browser()->loading());
        EXPECT_TRUE(figure_titles_.empty());
        for (int i = 0; i < 10000 && w.log_browser()->loading(); ++i)
        {
            w.log_browser()->poll_loading();
            ui_[0]->run_background_ticks();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_EQ(w.log_browser()->files().size(), 2u);
    };
    finish_reading(restart({kLog, "--compare", second_log()}));
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview - px4_fixture.ulg"});
    EXPECT_EQ(ui_[0]->title_document(), "px4_fixture.ulg");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    ui_[0]->run_background_ticks();
    EXPECT_NE(session_text().find("second.ulg"), std::string::npos) << session_text();

    // The last session waits for its logs too.
    finish_reading(restart({}));
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview - px4_fixture.ulg"});
    EXPECT_EQ(loader_->status()[0].problem, "");
}

// What was open comes back at the next start without arguments.
TEST_F(Px4PluginTest, TheLastSessionComesBack)
{
    restart({kLog, "--compare", second_log(), "--window-s", "25"});
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));   // looked at once a second
    ui_[0]->run_background_ticks();
    const std::string saved = session_text();
    EXPECT_NE(saved.find("px4_fixture.ulg"), std::string::npos) << saved;
    EXPECT_NE(saved.find("second.ulg"), std::string::npos) << saved;
    EXPECT_NE(saved.find("\"fields\""), std::string::npos) << saved;

    WindowHost& again = restart({});
    EXPECT_EQ(again.log_browser()->files().size(), 2u);
    EXPECT_EQ(ui_[0]->title_document(), "px4_fixture.ulg");
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview - px4_fixture.ulg"});
    EXPECT_EQ(loader_->status()[0].problem, "");
}

// Every tab with plots comes back, under its name and in its place, and the one that was in
// front is in front again.
TEST_F(Px4PluginTest, EveryTabOfTheLastSessionComesBack)
{
    WindowHost&                w    = restart({kLog});
    ui::logs::LogBrowserPanel& logs = *w.log_browser();
    const uint32_t             file = logs.files().front().id;
    for (const char* title : {"My volts", "My amperes"})
    {
        Figure* figure = logs.new_figure(title);
        ASSERT_NE(figure, nullptr);
        ASSERT_NE(logs.plot_payload({file, 0}, &figure->subplot(1, 1, 1)), nullptr);
    }
    ASSERT_NE(logs.new_figure("Empty"), nullptr);
    FigureManager& figures = w.figures();
    const auto     ids     = figures.figure_ids();
    ASSERT_GE(ids.size(), 4u);
    const auto volts =
        std::find_if(ids.begin(),
                     ids.end(),
                     [&](FigureId id) { return figures.get_title(id) == "My volts"; });
    ASSERT_NE(volts, ids.end());
    figures.queue_switch(*volts);
    figures.process_pending();
    const std::string saved = saved_session();
    EXPECT_NE(saved.find("My amperes"), std::string::npos) << saved;

    WindowHost& again = restart({});
    EXPECT_EQ(figure_titles_,
              (std::vector<std::string>{"Flight Overview", "My volts", "My amperes"}));
    again.figures().process_pending();
    EXPECT_EQ(again.figures().get_title(again.figures().active_index()), "My volts");
    EXPECT_EQ(loader_->status()[0].problem, "");
}

// Closed right after a change: the session is looked at once more.
TEST_F(Px4PluginTest, AChangeJustBeforeClosingIsKept)
{
    restart({kLog});
    saved_session();
    ui_[0]->log_browser_panel.close_file(ui_[0]->log_browser_panel.files().front().id);
    ASSERT_TRUE(hosts_[0]->open_path(second_log()));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(session_text().find("second.ulg"), std::string::npos);   // not yet
    loader_->detach_window(*hosts_[0]);
    EXPECT_NE(session_text().find("second.ulg"), std::string::npos) << session_text();
}

// The last log is on a drive that is not there: it and its plots stay
// remembered, and another log opened meanwhile gets them.
TEST_F(Px4PluginTest, ALastLogThatIsAwayIsNotForgotten)
{
    std::ofstream(dir_ / "px4_session.json") << R"({"version": 1, "last_file": "/no/such.ulg",
        "groups": [{"title": "Volts", "fields": [
            {"topic": "battery_status", "field": "voltage_v"}]}]})";
    WindowHost&       w = restart({"--link", "udp://:14999"});
    const std::string s = saved_session();
    EXPECT_NE(s.find("/no/such.ulg"), std::string::npos) << s;
    EXPECT_NE(s.find("Volts"), std::string::npos) << s;
    EXPECT_NE(s.find("14999"), std::string::npos) << s;

    ASSERT_TRUE(w.open_path(kLog));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Last session"});
    EXPECT_EQ(saved_session().find("/no/such.ulg"), std::string::npos);
}

// The program may be started from another folder next time.
TEST_F(Px4PluginTest, TheSessionNamesItsLogsInFull)
{
    const auto log    = std::filesystem::path(second_log());
    const auto before = std::filesystem::current_path();
    std::filesystem::current_path(dir_);
    restart({"second.ulg"});
    const std::string s = saved_session();
    std::filesystem::current_path(before);
    EXPECT_EQ(ui_[0]->title_document(), "second.ulg");
    EXPECT_NE(s.find(log.parent_path().filename().string()), std::string::npos) << s;
}

// Plots of a vehicle do not take the place of those of a log that is asked for.
TEST_F(Px4PluginTest, ALogAfterALiveSessionGetsItsUsualPlots)
{
    std::ofstream(dir_ / "px4_session.json") << R"({"version": 1, "last_file": "",
        "groups": [{"title": "Roll", "fields": [
            {"topic": "ATTITUDE", "field": "roll", "live": true}]}]})";
    restart({kLog});
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview"});
}

// The alignment of the last two logs says nothing about two others.
TEST_F(Px4PluginTest, AnotherComparisonStartsUnaligned)
{
    std::ofstream(dir_ / "px4_session.json")
        << R"({"version": 1, "last_file": "/no/a.ulg", "comparison_file": "/no/b.ulg",
            "comparison_manual_offset_s": 3.25, "groups": []})";
    restart({kLog, "--compare", second_log()});
    const std::string s = saved_session();
    EXPECT_NE(s.find("second.ulg"), std::string::npos) << s;
    EXPECT_EQ(s.find("3.25"), std::string::npos) << s;
}

TEST_F(Px4PluginTest, TheSameComparisonKeepsItsAlignment)
{
    std::ofstream(dir_ / "px4_session.json") << nlohmann::json{{"version", 1},
                                                               {"last_file", kLog},
                                                               {"comparison_file", second_log()},
                                                               {"comparison_manual_offset_s", 3.25},
                                                               {"groups", nlohmann::json::array()}};
    restart({kLog, "--compare", second_log()});
    EXPECT_NE(saved_session().find("3.25"), std::string::npos);
}

// The window that kept the session is closed: the next one with a log does.
TEST_F(Px4PluginTest, TheSessionOutlivesItsFirstWindow)
{
    restart({kLog});
    WindowHost& other = window(1);
    wire_files(1);
    loader_->attach_window(other);
    loader_->detach_window(*hosts_[0]);
    std::filesystem::remove(dir_ / "px4_session.json");
    EXPECT_EQ(saved_session(1), "");   // no log: nothing to say
    ASSERT_TRUE(other.open_path(second_log()));
    ui_[1]->run_background_ticks();
    EXPECT_NE(saved_session(1).find("second.ulg"), std::string::npos);
}

// Switched off and on in the Plugins panel: what is open is not drawn again.
TEST_F(Px4PluginTest, SwitchedOnAgainItLeavesOpenLogsAlone)
{
    WindowHost& w = restart({kLog});
    figure_titles_.clear();
    loader_->detach_window(w);
    loader_->attach_window(w);
    ui_[0]->run_background_ticks();
    EXPECT_TRUE(figure_titles_.empty());
    ASSERT_TRUE(w.open_path(second_log()));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview - second.ulg"});
}

// Beside the plots at every start: nothing saves where the user put them, so
// from the second start on the Log Browser floated over the plots.
TEST_F(Px4PluginTest, ThePanelsAreDockedAtEveryStart)
{
    const auto share = [this](const char* id)
    { return ui_[0]->app_shell->panels().find(id)->dock_share(); };
    restart({kLog});
    EXPECT_GT(share("core.logs"), 0.0f);
    EXPECT_GT(share("px4.mavlink"), 0.0f);
    saved_session();
    restart({});
    EXPECT_GT(share("core.logs"), 0.0f);
    EXPECT_GT(share("px4.mavlink"), 0.0f);
}

TEST_F(Px4PluginTest, ASecondLogThatCannotBeReadSaysWhy)
{
    const std::string bad = (dir_ / "bad.ulg").string();
    std::ofstream(bad) << "not a log";
    restart({kLog, "--compare", bad});
    ASSERT_EQ(ui_[0]->toasts.size(), 1u);
    EXPECT_EQ(ui_[0]->toasts.toasts()[0].detail.find("Opened"), std::string::npos)
        << ui_[0]->toasts.toasts()[0].detail;
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview"});
}

// The next log has none of the fields of the last plots: it gets its usual ones.
TEST_F(Px4PluginTest, ASessionWithoutItsLogStartsEmpty)
{
    std::ofstream(dir_ / "px4_session.json") << R"({"version": 1, "last_file": "/no/such.ulg",
        "groups": [{"title": "x", "fields": [{"topic": "vehicle_attitude", "field": "roll"}]}]})";
    WindowHost& w = restart({});
    EXPECT_TRUE(w.log_browser()->files().empty());
    EXPECT_TRUE(figure_titles_.empty());
    ASSERT_TRUE(w.open_path(kLog));
    ui_[0]->run_background_ticks();
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview"});
}

// The link, its switches and the window of the last run are used again, unless
// the command line gives others.
TEST_F(Px4PluginTest, TheCommandLineGoesBeforeTheLastSession)
{
    const char* const last =
        R"({"version": 1, "last_file": "", "history_window_s": 25, "link": "udp://:14999",
            "send_heartbeat": true, "rate_requests": false, "groups": []})";
    const auto saved = [this]
    {
        std::filesystem::remove(dir_ / "px4_session.json");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        ui_[0]->run_background_ticks();
        return session_text();
    };
    const auto has = [](const std::string& text, const char* entry)
    { return text.find(entry) != std::string::npos; };
    std::ofstream(dir_ / "px4_session.json") << last;
    restart({kLog});
    std::string s = saved();
    EXPECT_TRUE(has(s, R"("link": "udp://:14999")")) << s;
    EXPECT_TRUE(has(s, R"("history_window_s": 25.0)")) << s;
    EXPECT_TRUE(has(s, R"("send_heartbeat": true)")) << s;
    EXPECT_TRUE(has(s, R"("rate_requests": false)")) << s;

    std::ofstream(dir_ / "px4_session.json") << last;
    restart({kLog, "--link", "udp://:0", "--window-s", "20", "--no-heartbeat"});
    s = saved();
    EXPECT_TRUE(has(s, R"("link": "udp://:0")")) << s;
    EXPECT_TRUE(has(s, R"("history_window_s": 20.0)")) << s;
    EXPECT_TRUE(has(s, R"("send_heartbeat": false)")) << s;
}

// The other log of a comparison is gone: the first one opens with its own plots.
TEST_F(Px4PluginTest, ALastSessionWithoutItsSecondLogShowsTheFirst)
{
    std::ofstream(dir_ / "px4_session.json")
        << R"({"version": 1, "comparison_file": "/no/such.ulg", "last_file": ")" << kLog << R"(",
        "groups": [{"title": "Volts", "fields": [
            {"topic": "battery_status", "field": "voltage_v"},
            {"topic": "battery_status", "field": "voltage_v", "log": 1}]}]})";
    WindowHost& w = restart({});
    ASSERT_EQ(w.log_browser()->files().size(), 1u);
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Last session"});
    const auto figures = registry_.all_ids();
    ASSERT_FALSE(figures.empty());
    const auto& axes = registry_.get(figures.back())->axes();
    ASSERT_EQ(axes.size(), 1u);
    size_t fields = 0;
    for (const auto& s : axes[0]->series())
        fields += s->is_reference_line() ? 0 : 1;
    EXPECT_EQ(fields, 1u);
    EXPECT_EQ(loader_->status()[0].problem, "");
}

TEST_F(Px4PluginTest, LivePlotsOfTheLastSessionWaitForTheVehicle)
{
    std::ofstream(dir_ / "px4_session.json") << R"({"version": 1, "last_file": "",
        "groups": [{"title": "Roll", "fields": [
            {"topic": "ATTITUDE", "field": "roll", "live": true}]}]})";
    restart({});
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Live"});
    const auto figures = registry_.all_ids();
    ASSERT_FALSE(figures.empty());
    const auto& axes = registry_.get(figures.back())->axes();
    ASSERT_EQ(axes.size(), 1u);
    ASSERT_EQ(axes[0]->series().size(), 1u);
    EXPECT_EQ(axes[0]->title(), "Roll");
}

TEST_F(Px4PluginTest, ADamagedSessionIsReportedAndLeftAside)
{
    std::ofstream(dir_ / "px4_session.json") << "{ not json";
    restart({kLog});
    EXPECT_EQ(figure_titles_, std::vector<std::string>{"Flight Overview"});
    ASSERT_EQ(ui_[0]->toasts.size(), 1u);
    EXPECT_EQ(ui_[0]->toasts.toasts()[0].title, "Session not restored");
}

TEST_F(Px4PluginTest, SpectraItselfKeepsNoPx4Session)
{
    NativePluginLoader& loader = load();
    WindowHost&         w      = window(0);
    wire_files(0);
    loader.attach_window(w);
    ASSERT_TRUE(w.open_path(kLog));
    ui_[0]->run_background_ticks();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    ui_[0]->run_background_ticks();
    EXPECT_FALSE(std::filesystem::exists(dir_ / "px4_session.json"));
}
