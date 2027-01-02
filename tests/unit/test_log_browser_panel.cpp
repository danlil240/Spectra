// Tests for the Log Browser panel (src/ui/logs/): opening dropped log files
// through the registry, plotting a field into axes with double-precision
// timestamps, the axes-provider fallback, and an ImGui draw smoke test.

#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/data_binding.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "io/logs/mcap_log_reader.hpp"
#include "io/logs/ulog_log_reader.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data_sidebar/builtin_providers.hpp"
#include "ui/data_sidebar/data_sidebar.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/theme/theme.hpp"
#include "ulog_builder.hpp"

#ifdef SPECTRA_HAS_MCAP
    #include <mcap/writer.hpp>
#endif

using spectra::Axes;
using spectra::Figure;
using spectra::LineSeries;
using spectra::ui::logs::LogBrowserPanel;
using spectra::ui::logs::LogFieldDragPayload;

namespace
{

std::string fixture_ulog()
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";
}

std::string temp_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_log_panel_" + name)).string();
}

double x_at(const LineSeries& s, size_t i)
{
    return s.x_offset() + static_cast<double>(s.x_data()[i]);
}

// Series that are fields, not reference lines.
size_t field_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (!s->is_reference_line())
            ++n;
    return n;
}

}   // namespace

TEST(LogBrowserPanel, DroppedULogOpensAndPlotsIntoAxes)
{
    spectra::logs::LogReaderRegistry reg;
    spectra::logs::register_builtin_log_readers(reg);
    LogBrowserPanel panel;
    panel.set_registry(&reg);

    // What the app's file-drop handler checks before opening.
    EXPECT_TRUE(panel.can_open(fixture_ulog()));
    EXPECT_FALSE(panel.can_open(temp_path("data.csv")));

    EXPECT_FALSE(panel.is_visible());
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    EXPECT_TRUE(panel.is_visible());   // opening shows the panel
    EXPECT_FALSE(panel.status_is_error());
    ASSERT_EQ(panel.files().size(), 1u);

    const auto& file = panel.files()[0];
    EXPECT_EQ(file.name, "px4_fixture.ulg");
    ASSERT_EQ(file.tree.children.size(), 3u);   // three topics
    EXPECT_EQ(file.tree.children[1].name, "sensor_combined");

    const auto idx = file.reader->find_field("sensor_combined", "gyro_rad[2]");
    ASSERT_TRUE(idx.has_value());

    Figure fig({.width = 640, .height = 480});
    Axes&  ax = fig.subplot(1, 1, 1);

    // A drag payload dropped on the axes.
    LogFieldDragPayload payload{file.id, static_cast<uint32_t>(*idx)};
    auto*               line = dynamic_cast<LineSeries*>(panel.plot_payload(payload, &ax));
    ASSERT_NE(line, nullptr) << panel.status();
    ASSERT_EQ(field_count(ax), 1u);
    EXPECT_EQ(line->label(), "sensor_combined/gyro_rad[2]");
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    ASSERT_EQ(line->x_data().size(), 10u);
    for (size_t i = 0; i < 10; ++i)
    {
        EXPECT_NEAR(x_at(*line, i), 1.0 + 0.1 * static_cast<double>(i), 1e-6);
        EXPECT_FLOAT_EQ(line->y_data()[i], 0.5f * static_cast<float>(i));
    }

    // A second field adds a second series to the same axes.
    ASSERT_NE(panel.plot_field(file.id, 0, &ax), nullptr);
    EXPECT_EQ(field_count(ax), 2u);
}

// A text of a log is a strip of states; a mode number is drawn as steps.
TEST(LogBrowserPanel, ATextFieldIsPlottedAsStates)
{
    ULogBuilder b;
    b.add_format("st:uint64_t timestamp;char[8] word;uint8_t mode;float v;");
    b.add_subscription(0, 1, "st");
    const std::array<const char*, 4> words = {"IDLE", "RUN", "", "IDLE"};
    for (size_t i = 0; i < words.size(); ++i)
    {
        std::vector<uint8_t> row(13, 0);
        const std::string    word = words[i];
        std::copy(word.begin(), word.end(), row.begin());
        row[8] = static_cast<uint8_t>(i / 2);
        b.add_data(1, 1'000'000 + i * 500'000, row.data(), row.size());
    }
    const std::string path = b.write_to_file(temp_path("words.ulg"));
    {
        LogBrowserPanel panel;
        ASSERT_TRUE(panel.open_file(path)) << panel.status();
        const auto& file  = panel.files()[0];
        const auto  field = [&](const char* name)
        { return static_cast<uint32_t>(file.reader->find_field("st", name).value()); };
        Figure fig({.width = 640, .height = 480});
        Axes&  ax = fig.subplot(1, 1, 1);

        auto* states =
            dynamic_cast<spectra::StateSeries*>(panel.plot_payload({file.id, field("word")}, &ax));
        ASSERT_NE(states, nullptr) << panel.status();
        ASSERT_EQ(states->point_count(), 4u);
        EXPECT_EQ(states->name_at(1), "RUN");
        EXPECT_EQ(states->name_at(2), "");
        EXPECT_NEAR(states->x_offset() + states->x_at(1), 1.5, 1e-9);
        EXPECT_EQ(states->label(), "st/word");

        // As a layout has it: filled later, a strip but not a line.
        const auto source = *spectra::parse_data_binding(states->data_binding());
        Figure     layout({.width = 640, .height = 480});
        Axes&      later = layout.subplot(1, 1, 1);
        auto&      strip = later.states();
        EXPECT_EQ(panel.fill_series(source, later, strip), "");
        EXPECT_EQ(strip.name_at(3), "IDLE");
        EXPECT_NE(panel.fill_series(source, later, later.line()).find("holds text"),
                  std::string::npos);
        // Numbers in a strip.
        const auto* mode = panel.plot_field(file.id, field("mode"), &ax);
        ASSERT_NE(mode, nullptr);
        EXPECT_EQ(mode->draw_style(), spectra::DrawStyle::StepsPost);
        const auto number = *spectra::parse_data_binding(mode->data_binding());
        EXPECT_EQ(panel.fill_series(number, later, strip), "");
        EXPECT_EQ(strip.name_at(3), "1");
        const auto* v = panel.plot_field(file.id, field("v"), &ax);
        ASSERT_NE(v, nullptr);
        EXPECT_EQ(v->draw_style(), spectra::DrawStyle::Default);

        // The table of numbers has no words.
        EXPECT_EQ(panel.plot_field(file.id, field("word"), &ax), nullptr);
        EXPECT_NE(panel.status().find("is a text field"), std::string::npos) << panel.status();
    }
    std::filesystem::remove(path);
}

// What a layout stores of a plotted field, and how it finds that again.
TEST(LogBrowserPanel, APlottedFieldNamesItsSource)
{
    ULogBuilder b;
    b.add_format("gps:uint64_t timestamp;float alt;");
    b.add_subscription(0, 1, "gps");
    b.add_subscription(1, 2, "gps");
    for (size_t i = 0; i < 3; ++i)
        for (const uint16_t id : {1, 2})
        {
            const float v = static_cast<float>(10 * id + i);
            b.add_data(id, 1'000'000 * (i + 1), reinterpret_cast<const uint8_t*>(&v), sizeof(v));
        }
    const std::string path = b.write_to_file(temp_path("two_gps.ulg"));

    LogBrowserPanel          panel;
    std::vector<std::string> changes;
    panel.set_files_changed_callback([&](const std::string& opened) { changes.push_back(opened); });
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    const auto& reader = *panel.files()[0].reader;
    Figure      fig({.width = 640, .height = 480});
    Axes&       ax = fig.subplot(1, 1, 1);
    for (const auto& [topic, binding] : {std::pair{"gps", std::string("ulog://gps.alt")},
                                         std::pair{"gps[1]", std::string("ulog://gps/1.alt")}})
    {
        const auto field = reader.find_field(topic, "alt");
        ASSERT_TRUE(field) << topic;
        const LineSeries* line = panel.plot_field(panel.files()[0].id, *field, &ax);
        ASSERT_NE(line, nullptr) << panel.status();
        const std::string named = binding + "?file=" + spectra::ui::logs::log_source(path);
        EXPECT_EQ(line->data_binding(), named);

        const auto parsed = spectra::parse_data_binding(binding);
        ASSERT_TRUE(parsed);
        LineSeries again;
        EXPECT_EQ(panel.fill_series(*parsed, ax, again), "");
        EXPECT_TRUE(std::ranges::equal(again.y_data(), line->y_data())) << topic;
        ASSERT_NE(panel.file_with(*parsed), nullptr);
        EXPECT_EQ(panel.file_with(*parsed)->path, path);

        // Which of the open logs it is counts, when it is named.
        auto from = spectra::parse_data_binding(named);
        ASSERT_TRUE(from);
        EXPECT_EQ(panel.fill_series(*from, ax, again), "");
        from->file = "/elsewhere/other.ulg";
        EXPECT_EQ(panel.fill_series(*from, ax, again), "other.ulg is not open");
        EXPECT_EQ(again.point_count(), line->point_count());
    }

    LineSeries none;
    const auto fill = [&](const char* uri)
    { return panel.fill_series(*spectra::parse_data_binding(uri), ax, none); };
    EXPECT_EQ(fill("ulog://gps.lat"), "no gps/lat in the open log");
    EXPECT_EQ(fill("log://gps.alt"), "no recording is open");   // that is another format
    EXPECT_EQ(none.point_count(), 0u);
    panel.close_file(panel.files()[0].id);
    EXPECT_EQ(fill("ulog://gps.alt"), "no ULog is open");
    EXPECT_EQ(changes, (std::vector<std::string>{path, ""}));
    std::filesystem::remove(path);
}

// A drone that moves a centimetre per sample: a float holds latitudes in steps
// of 0.4 m, which would draw stairs.
TEST(LogBrowserPanel, GpsPositionsArePlottedExactly)
{
    ULogBuilder b;
    b.add_format("gps:uint64_t timestamp;double lat;");
    b.add_subscription(0, 1, "gps");
    const auto lat = [](size_t i) { return 47.3977419 + 1e-7 * static_cast<double>(i); };
    for (size_t i = 0; i < 20; ++i)
    {
        const double v = lat(i);
        b.add_data(1, 1'000'000 + 100'000 * i, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
    }
    const std::string path = b.write_to_file(temp_path("gps.ulg"));

    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    Figure            fig({.width = 640, .height = 480});
    const LineSeries* line = panel.plot_field(panel.files()[0].id, 0, &fig.subplot(1, 1, 1));
    ASSERT_NE(line, nullptr) << panel.status();
    ASSERT_EQ(line->point_count(), 20u);
    for (size_t i = 0; i < 20; ++i)
        EXPECT_NEAR(line->y_offset() + line->y_at(i), lat(i), 1e-12);
    std::filesystem::remove(path);
}

// The same field of two logs on one plot: the legend tells them apart by the file.
TEST(LogBrowserPanel, TheSameFieldOfTwoLogsIsNamedByItsFile)
{
    const auto log = [](const char* name, float first)
    {
        ULogBuilder b;
        b.add_format("gps:uint64_t timestamp;float alt;float lat;");
        b.add_subscription(0, 1, "gps");
        for (size_t i = 0; i < 3; ++i)
        {
            const float v[2] = {first + static_cast<float>(i), 1.0f};
            b.add_data(1, 1'000'000 * (i + 1), reinterpret_cast<const uint8_t*>(v), sizeof(v));
        }
        return b.write_to_file(temp_path(name));
    };
    const std::string a = log("first.ulg", 1.0f);
    const std::string b = log("second.ulg", 5.0f);
    const std::string c = log("third.ulg", 9.0f);
    LogBrowserPanel   panel;
    ASSERT_TRUE(panel.open_file(a)) << panel.status();
    ASSERT_TRUE(panel.open_file(b)) << panel.status();
    ASSERT_TRUE(panel.open_file(c)) << panel.status();
    Figure     fig({.width = 640, .height = 480});
    Axes&      ax   = fig.subplot(1, 1, 1);
    const auto plot = [&](size_t file, const char* field)
    {
        const auto i = panel.files()[file].reader->find_field("gps", field);
        return panel.plot_field(panel.files()[file].id, *i, &ax);
    };
    LineSeries* first = plot(0, "alt");
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->label(), "gps/alt");
    LineSeries* other = plot(0, "lat");
    ASSERT_NE(other, nullptr);

    LineSeries* second = plot(1, "alt");
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(first->label(), "gps/alt (spectra_log_panel_first)");
    EXPECT_EQ(second->label(), "gps/alt (spectra_log_panel_second)");
    EXPECT_EQ(other->label(), "gps/lat") << "only one log has it here";

    // A name the user gave stays.
    first->label("reference");
    LineSeries* third = plot(2, "alt");
    ASSERT_NE(third, nullptr);
    EXPECT_EQ(first->label(), "reference");
    EXPECT_EQ(second->label(), "gps/alt (spectra_log_panel_second)");
    EXPECT_EQ(third->label(), "gps/alt (spectra_log_panel_third)");
    for (const auto& p : {a, b, c})
        std::filesystem::remove(p);
}

// Closing a log in the Data sidebar is an undo step, as closing a CSV file is.
TEST(LogFileProvider, ClosingALogCanBeUndone)
{
    using namespace spectra::ui::data_sidebar;
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    const uint32_t       id = panel.files()[0].id;
    DataSidebar          sidebar;
    BuiltinProviderHooks hooks;
    hooks.log_panel = &panel;
    sidebar.set_csv_provider(install_builtin_providers(sidebar.model(), hooks));
    spectra::UndoManager undo;
    sidebar.set_undo_manager(&undo);
    sidebar.model().refresh();
    const auto source_row = [&]
    {
        const auto& rows = sidebar.model().rows();
        size_t      i    = 0;
        while (i < rows.size() && rows[i].kind != RowKind::Source)
            ++i;
        return i;
    };

    ASSERT_TRUE(sidebar.close_source_row(source_row()));
    EXPECT_TRUE(panel.files().empty());
    EXPECT_NE(sidebar.model().status().find("Ctrl+Z"), std::string::npos)
        << sidebar.model().status();
    ASSERT_TRUE(undo.can_undo());
    EXPECT_EQ(undo.undo_description(), "Close px4_fixture.ulg");

    // The same log: fields dragged or marked before still belong to it.
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(panel.files().size(), 1u);
    EXPECT_EQ(panel.files()[0].id, id);
    EXPECT_FALSE(panel.files()[0].reader->fields().empty());
    EXPECT_EQ(sidebar.model().source_count(), 1u);
    ASSERT_TRUE(undo.redo());
    EXPECT_TRUE(panel.files().empty());

    // Opened again meanwhile: undo adds no second copy.
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(panel.files().size(), 1u);
}

TEST(LogBrowserPanel, UsesAxesProviderWithoutTarget)
{
    LogBrowserPanel panel;   // no registry wired: built-in readers
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    const uint32_t id = panel.files()[0].id;

    // No provider and no target: nothing to plot into.
    EXPECT_FALSE(panel.has_axes_provider());
    EXPECT_EQ(panel.plot_field(id, 0), nullptr);
    EXPECT_TRUE(panel.status_is_error());

    Figure fig({.width = 640, .height = 480});
    int    calls = 0;
    panel.set_axes_provider(
        [&]() -> Axes*
        {
            ++calls;
            return &fig.subplot(1, 1, 1);
        });
    ASSERT_NE(panel.plot_field(id, 0), nullptr);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(field_count(*fig.axes().front()), 1u);

    // Bad indices fail without touching the axes.
    EXPECT_EQ(panel.plot_field(id, 999), nullptr);
    EXPECT_EQ(panel.plot_field(id + 100, 0), nullptr);
    EXPECT_EQ(field_count(*fig.axes().front()), 1u);
}

TEST(LogBrowserPanel, ReopenReplacesAndCloseRemoves)
{
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    const uint32_t first = panel.files()[0].id;
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    ASSERT_EQ(panel.files().size(), 1u);
    EXPECT_NE(panel.files()[0].id, first);   // stale drag payloads cannot resolve
    EXPECT_EQ(panel.find_file(first), nullptr);

    panel.close_file(panel.files()[0].id);
    EXPECT_TRUE(panel.files().empty());
}

TEST(LogBrowserPanel, OpenFailureIsReported)
{
    const std::string bad = temp_path("broken.ulg");
    {
        std::ofstream out(bad, std::ios::binary);
        out << "definitely not a ulog";
    }
    LogBrowserPanel panel;
    EXPECT_FALSE(panel.open_file(bad));
    EXPECT_TRUE(panel.status_is_error());
    EXPECT_FALSE(panel.status().empty());
    EXPECT_TRUE(panel.files().empty());
    EXPECT_TRUE(panel.is_visible());   // so the error is seen
    std::filesystem::remove(bad);
}

// A log that is not there: the panel says so, with the whole path that was tried.
TEST(LogBrowserPanel, AMissingLogIsNamedByItsFullPath)
{
    const std::string full = std::filesystem::absolute("no_such_folder/missing.ulg").string();
    LogBrowserPanel   panel;
    EXPECT_FALSE(panel.open_file("no_such_folder/missing.ulg"));
    EXPECT_TRUE(panel.status_is_error());
    EXPECT_NE(panel.status().find(full), std::string::npos) << panel.status();
    EXPECT_EQ(panel.open("no_such_folder/missing.ulg"), LogBrowserPanel::OpenState::Failed);
    EXPECT_NE(panel.status().find(full), std::string::npos) << panel.status();
}

// ─── Reading on a worker thread ──────────────────────────────────────────────

namespace
{

// A log whose open() goes on until it is let go or cancelled.
struct SlowLog
{
    std::atomic<int>  started{0};
    std::atomic<bool> finish{false};
};

class SlowReader final : public spectra::logs::LogReader
{
   public:
    explicit SlowReader(SlowLog& log) : log_(log) {}
    std::string_view format_name() const override { return "Slow"; }
    bool             open(const std::string& path) override
    {
        path_ = path;
        if (hooks_.bytes_read)
            *hooks_.bytes_read = 5;
        ++log_.started;
        while (!log_.finish)
        {
            if (hooks_.cancel && *hooks_.cancel)
                return fail("cancelled");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
    const std::vector<spectra::logs::LogField>& fields() const override { return fields_; }
    bool read(size_t, spectra::logs::LogSeries&) const override { return false; }

   private:
    SlowLog&                             log_;
    std::vector<spectra::logs::LogField> fields_;
};

// A recording of which a part is missing.
class PartReader final : public spectra::logs::LogReader
{
   public:
    std::string_view format_name() const override { return "Part"; }
    bool             open(const std::string& path) override
    {
        path_     = path;
        fields_   = {{"/imu", "x", "float", "", 3}, {"/scan", "angle", "float", "", 3}};
        left_out_ = {{"/image", "data", "an array of 900 values"},
                     {"/scan", "ranges", "an array of 360 values"}};
        warnings_ = {"read up to 7 s", "/gps: skipped"};
        return true;
    }
    const std::vector<spectra::logs::LogField>& fields() const override { return fields_; }
    bool read(size_t, spectra::logs::LogSeries&) const override { return false; }

   private:
    std::vector<spectra::logs::LogField> fields_;
};

class LogBrowserLoading : public ::testing::Test
{
   protected:
    using State = LogBrowserPanel::OpenState;

    void SetUp() override
    {
        spectra::logs::register_builtin_log_readers(registry_);
        registry_.register_format({"Slow", {"slow"}, /*background=*/true},
                                  [this] { return std::make_unique<SlowReader>(slow_); });
        registry_.register_format({"Plugin", {"plug"}},
                                  [this] { return std::make_unique<SlowReader>(slow_); });
        panel_.set_registry(&registry_);
        panel_.set_background_bytes(0);
    }
    void TearDown() override
    {
        for (const auto& p : files_)
            std::filesystem::remove(p);
    }

    // A file of 10 bytes.
    std::string file(const std::string& name)
    {
        files_.push_back(temp_path(name));
        std::ofstream(files_.back(), std::ios::binary) << "0123456789";
        return files_.back();
    }
    State open(const std::string& path)
    {
        return panel_.open(path, [this](State s) { done_.push_back(s); });
    }
    // Frames until `n` files are done.
    bool wait_done(size_t n)
    {
        for (int i = 0; i < 10000 && done_.size() < n; ++i)
        {
            panel_.poll_loading();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done_.size() == n;
    }

    SlowLog                          slow_;
    spectra::logs::LogReaderRegistry registry_;
    std::vector<std::string>         files_;
    std::vector<State>               done_;
    LogBrowserPanel                  panel_;
};

}   // namespace

TEST_F(LogBrowserLoading, ALargeLogIsAddedWhenItHasBeenRead)
{
    ASSERT_EQ(open(fixture_ulog()), State::Loading);
    EXPECT_TRUE(panel_.is_loading(fixture_ulog()));
    ASSERT_TRUE(panel_.loading());
    EXPECT_EQ(panel_.loading()->name, "px4_fixture.ulg");
    EXPECT_TRUE(panel_.files().empty());

    ASSERT_TRUE(wait_done(1));
    EXPECT_EQ(done_[0], State::Opened);
    EXPECT_FALSE(panel_.loading());
    ASSERT_EQ(panel_.files().size(), 1u);
    LogBrowserPanel at_once;
    ASSERT_TRUE(at_once.open_file(fixture_ulog()));
    EXPECT_EQ(panel_.files()[0].reader->fields().size(),
              at_once.files()[0].reader->fields().size());
    EXPECT_EQ(panel_.status(), at_once.status());
}

// Undo of closing two logs, while the first is still being read: each has its own id and plots.
TEST_F(LogBrowserLoading, ClosedLogsAreReopenedWhileOthersAreLoading)
{
    using spectra::ui::logs::LogFileInfo;
    using spectra::ui::logs::LogFileView;
    struct View final : LogFileView
    {
        struct Plots final : PlotState
        {
            std::string of;
        };
        std::string                of, given;
        void                       draw(spectra::Figure*) override {}
        std::unique_ptr<PlotState> take_plot_state() override
        {
            auto plots = std::make_unique<Plots>();
            plots->of  = of;
            return plots;
        }
        void give_plot_state(std::unique_ptr<PlotState> state) override
        {
            if (state)
                given = static_cast<Plots&>(*state).of;
        }
    };
    panel_.add_file_view(
        [](LogBrowserPanel&, const LogFileInfo& info)
        {
            auto view = std::make_unique<View>();
            view->of  = info.path;
            return view;
        });
    const std::string a = file("a.slow"), b = file("b.slow");
    for (const bool b_at_once : {false, true})
    {
        SCOPED_TRACE(b_at_once ? "b is read at once" : "b waits for a");
        slow_.finish = true;
        panel_.set_background_bytes(11);
        ASSERT_EQ(open(a), State::Opened);
        ASSERT_EQ(open(b), State::Opened);
        const uint32_t id_a = panel_.files()[0].id, id_b = panel_.files()[1].id;
        panel_.close_file(id_a);
        panel_.close_file(id_b);

        slow_.finish = false;
        panel_.set_background_bytes(0);
        ASSERT_TRUE(panel_.reopen_file(id_a));
        ASSERT_TRUE(panel_.is_loading(a));
        if (b_at_once)
        {
            slow_.finish = true;
            panel_.set_background_bytes(11);
        }
        ASSERT_TRUE(panel_.reopen_file(id_b));
        EXPECT_EQ(panel_.is_loading(b), !b_at_once);
        slow_.finish = true;
        for (int i = 0; i < 10000 && panel_.loading(); ++i)
        {
            panel_.poll_loading();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        ASSERT_EQ(panel_.files().size(), 2u);
        for (const auto& [id, path] : {std::pair{id_a, a}, std::pair{id_b, b}})
        {
            const auto* view = static_cast<const View*>(panel_.file_view(id));
            ASSERT_NE(view, nullptr) << path;
            EXPECT_EQ(view->of, path);
            EXPECT_EQ(view->given, path);
        }
        panel_.close_file(id_a);
        panel_.close_file(id_b);
    }
}

TEST_F(LogBrowserLoading, SmallFilesAndPluginFormatsAreReadAtOnce)
{
    slow_.finish = true;
    EXPECT_EQ(open(file("a.plug")), State::Opened);
    panel_.set_background_bytes(11);
    EXPECT_EQ(open(file("a.slow")), State::Opened);
    EXPECT_EQ(panel_.files().size(), 2u);
    EXPECT_FALSE(panel_.loading());
    EXPECT_TRUE(done_.empty());   // only for files that were Loading
}

TEST_F(LogBrowserLoading, FilesAreReadInTurnAndOneCanBeCancelled)
{
    const std::string a = file("a.slow"), b = file("b.slow");
    ASSERT_EQ(open(a), State::Loading);
    ASSERT_EQ(open(b), State::Loading);
    EXPECT_EQ(open(b), State::Loading);   // not a second time
    while (slow_.started < 1)
        std::this_thread::yield();
    EXPECT_FLOAT_EQ(panel_.loading()->fraction, 0.5f);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(slow_.started, 1);

    panel_.cancel_loading();
    ASSERT_TRUE(wait_done(1));
    EXPECT_EQ(done_[0], State::Cancelled);
    EXPECT_FALSE(panel_.status_is_error());
    EXPECT_TRUE(panel_.files().empty());
    EXPECT_FALSE(panel_.is_loading(a));
    EXPECT_EQ(panel_.loading()->name, std::filesystem::path(b).filename().string());

    slow_.finish = true;
    ASSERT_TRUE(wait_done(2));
    EXPECT_EQ(done_[1], State::Opened);
    ASSERT_EQ(panel_.files().size(), 1u);
    EXPECT_EQ(panel_.files()[0].path, b);
}

TEST_F(LogBrowserLoading, AFileThatCannotBeReadSaysWhy)
{
    const std::string bad = temp_path("bad_header.ulg");
    files_.push_back(bad);
    std::ofstream(bad, std::ios::binary) << "definitely not a ulog";
    ASSERT_EQ(open(bad), State::Loading);
    ASSERT_TRUE(wait_done(1));
    EXPECT_EQ(done_[0], State::Failed);
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(panel_.status().rfind("ULog: ", 0), 0u) << panel_.status();

    EXPECT_EQ(open("/no/such.ulg"), State::Failed);
}

TEST_F(LogBrowserLoading, ClosingTheWindowStopsReading)
{
    auto panel = std::make_unique<LogBrowserPanel>();
    panel->set_registry(&registry_);
    panel->set_background_bytes(0);
    bool called = false;
    ASSERT_EQ(panel->open(file("a.slow"), [&](State) { called = true; }), State::Loading);
    ASSERT_EQ(panel->open(file("b.slow")), State::Loading);
    panel.reset();   // returns although the log would never end
    EXPECT_FALSE(called);
}

TEST_F(LogBrowserLoading, TheULogReaderStopsWhenCancelled)
{
    const std::atomic<bool>      cancel{true};
    spectra::logs::ULogLogReader reader;
    reader.set_load_hooks({nullptr, &cancel});
    EXPECT_FALSE(reader.open(fixture_ulog()));
    EXPECT_NE(reader.last_error().find("cancelled"), std::string::npos);
}

// The Data panel tells what is missing from a recording: the Log Browser, which
// says it too, stays closed.
TEST(LogFileProvider, SaysWhatIsMissing)
{
    spectra::logs::LogReaderRegistry reg;
    reg.register_format({"Part", {"part"}}, [] { return std::make_unique<PartReader>(); });
    const std::string path = temp_path("some.part");
    std::ofstream(path) << "part";
    LogBrowserPanel panel;
    panel.set_registry(&reg);
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    std::filesystem::remove(path);

    spectra::ui::data_sidebar::LogFileProvider         provider(&panel);
    std::vector<spectra::ui::data_sidebar::DataSource> sources;
    provider.list_sources(sources);
    ASSERT_EQ(sources.size(), 1u);
    EXPECT_EQ(sources[0].warning, "read up to 7 s\n/gps: skipped");

    // Greyed out, beside the fields of their topic.
    const auto& fields = sources[0].fields;
    ASSERT_EQ(fields.size(), 4u);
    const char* names[] = {"/image data", "/imu x", "/scan angle", "/scan ranges"};
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(fields[i].group + " " + fields[i].name, names[i]);
        EXPECT_EQ(fields[i].disabled, i == 0 || i == 3) << i;
    }
    EXPECT_EQ(fields[3].reason, "an array of 360 values");
    const auto plotted = provider.plot_field(sources[0].key, fields[3].key, {});
    EXPECT_FALSE(plotted.ok);
    EXPECT_EQ(plotted.message, "ranges is an array of 360 values");
}

#ifdef SPECTRA_HAS_MCAP
// The constants of a ROS message are the names of its states.
TEST(LogBrowserPanel, EnumNumbersGetTheirNamesAsStates)
{
    const std::string path = temp_path("enum.mcap");
    {
        mcap::McapWriter        writer;
        mcap::McapWriterOptions opts("spectra-test");
        opts.compression = mcap::Compression::None;
        ASSERT_TRUE(writer.open(path, opts).ok());
        mcap::Schema schema("a/Status",
                            "ros2msg",
                            "byte OK=0\nbyte WARN=1\nbyte ERROR=2\nbyte level\n");
        writer.addSchema(schema);
        mcap::Channel ch("/status", "cdr", schema.id);
        writer.addChannel(ch);
        for (int i = 0; i < 4; ++i)
        {
            // Little endian, then the level: 0, 1, 2, 7.
            const std::array<std::byte, 5> cdr = {std::byte{0},
                                                  std::byte{1},
                                                  std::byte{0},
                                                  std::byte{0},
                                                  std::byte(i == 3 ? 7 : i)};
            mcap::Message                  m;
            m.channelId   = ch.id;
            m.logTime     = 1'000'000'000ull * static_cast<uint64_t>(i + 1);
            m.publishTime = m.logTime;
            m.data        = cdr.data();
            m.dataSize    = cdr.size();
            ASSERT_TRUE(writer.write(m).ok());
        }
        writer.close();
    }
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    Figure fig({.width = 640, .height = 480});
    Axes&  ax   = fig.subplot(1, 1, 1);
    auto*  line = panel.plot_field(panel.files()[0].id, 0, &ax);
    ASSERT_NE(line, nullptr) << panel.status();
    const std::string binding = line->data_binding();
    auto*             strip   = dynamic_cast<spectra::StateSeries*>(spectra::convert_series_now(
        ax,
        *line,
        spectra::PlotKind::States,
        [&](spectra::SeriesSnapshot& snap) { panel.name_states(binding, snap.state_names); }));
    ASSERT_NE(strip, nullptr);
    EXPECT_EQ(strip->state_names(), (std::vector<std::string>{"OK", "WARN", "ERROR", "7"}));

    // A layout that has the strip gets the names too.
    Figure layout({.width = 640, .height = 480});
    Axes&  later = layout.subplot(1, 1, 1);
    auto&  again = later.states();
    EXPECT_EQ(panel.fill_series(*spectra::parse_data_binding(binding), later, again), "");
    EXPECT_EQ(again.name_at(2), "ERROR");
    std::filesystem::remove(path);
}

// "/slow" at 0, 1, 2 s and "/fast" every 0.25 s, both of a day in 2023.
TEST(LogBrowserPanel, AFieldOfAnMcapOverAnother)
{
    const std::string path = temp_path("xy.mcap");
    {
        mcap::McapWriter        writer;
        mcap::McapWriterOptions opts("spectra-test");
        opts.compression = mcap::Compression::None;
        ASSERT_TRUE(writer.open(path, opts).ok());
        mcap::Schema schema("Value", "jsonschema", "{}");
        writer.addSchema(schema);
        mcap::Channel slow("/slow", "json", schema.id);
        mcap::Channel fast("/fast", "json", schema.id);
        writer.addChannel(slow);
        writer.addChannel(fast);
        for (int i = 0; i <= 8; ++i)
            for (const mcap::Channel* ch : {&slow, &fast})
            {
                if (ch == &slow && i % 4 != 0)
                    continue;
                const std::string json = "{\"v\": " + std::to_string(10.0 * i) + "}";
                mcap::Message     m;
                m.channelId   = ch->id;
                m.sequence    = 0;
                m.logTime     = 1'700'000'000'000'000'000ull + i * 250'000'000ull;
                m.publishTime = m.logTime;
                m.data        = reinterpret_cast<const std::byte*>(json.data());
                m.dataSize    = json.size();
                ASSERT_TRUE(writer.write(m).ok());
            }
        writer.close();
    }
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    const auto& reader = *panel.files()[0].reader;
    const auto  x      = reader.find_field("/slow", "v");
    const auto  y      = reader.find_field("/fast", "v");
    ASSERT_TRUE(x && y);
    Figure      fig({.width = 640, .height = 480});
    Axes&       ax   = fig.subplot(1, 1, 1);
    LineSeries* line = panel.plot_xy(panel.files()[0].id, *x, *y, &ax);
    ASSERT_NE(line, nullptr) << panel.status();
    ASSERT_EQ(line->point_count(), 9u);
    for (size_t i = 0; i < 9; ++i)
    {
        EXPECT_NEAR(x_at(*line, i), 10.0 * static_cast<double>(i), 1e-4);
        EXPECT_EQ(line->y_offset() + line->y_at(i), 10.0 * static_cast<double>(i));
    }
    EXPECT_EQ(line->data_binding(),
              "log:///fast.v?x=/slow.v&file=" + spectra::ui::logs::log_source(path));
    LineSeries& again = fig.subplot(2, 1, 2).line();
    EXPECT_EQ(panel.fill_series(*spectra::parse_data_binding(line->data_binding()),
                                *fig.axes()[1],
                                again),
              "");
    EXPECT_EQ(again.point_count(), 9u);
    std::filesystem::remove(path);
}

// QA S1-21: beside a log in seconds since boot, the fields of one in Unix time keep
// the time between them.
TEST(LogBrowserPanel, FieldsOfAnMcapBesideBootTimeShareTheirStart)
{
    const std::string path = temp_path("late.mcap");
    {
        mcap::McapWriter        writer;
        mcap::McapWriterOptions opts("spectra-test");
        opts.compression = mcap::Compression::None;
        ASSERT_TRUE(writer.open(path, opts).ok());
        mcap::Schema schema("Value", "jsonschema", "{}");
        writer.addSchema(schema);
        mcap::Channel first("/first", "json", schema.id);
        mcap::Channel late("/late", "json", schema.id);
        writer.addChannel(first);
        writer.addChannel(late);
        for (uint64_t i = 0; i <= 20; ++i)
            for (const mcap::Channel* ch : {&first, &late})
            {
                if (ch == &late && i < 7)
                    continue;
                const std::string json = "{\"v\": 1}";
                mcap::Message     m;
                m.channelId   = ch->id;
                m.logTime     = (1'700'000'000ull + i) * 1'000'000'000ull;
                m.publishTime = m.logTime;
                m.data        = reinterpret_cast<const std::byte*>(json.data());
                m.dataSize    = json.size();
                ASSERT_TRUE(writer.write(m).ok());
            }
        writer.close();
    }
    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    const auto& rec   = panel.files()[1];
    const auto  first = rec.reader->find_field("/first", "v");
    const auto  late  = rec.reader->find_field("/late", "v");
    ASSERT_TRUE(first && late);
    Figure      fig({.width = 640, .height = 480});
    Axes&       ax   = fig.subplot(1, 1, 1);
    LineSeries* boot = panel.plot_field(panel.files()[0].id, 0, &ax);
    ASSERT_NE(boot, nullptr) << panel.status();
    const double boot_start = x_at(*boot, 0);
    LineSeries*  a          = panel.plot_field(rec.id, *first, &ax);
    LineSeries*  b          = panel.plot_field(rec.id, *late, &ax);
    ASSERT_TRUE(a && b) << panel.status();
    EXPECT_NEAR(x_at(*a, 0), 0.0, 1e-6);
    EXPECT_NEAR(x_at(*b, 0), 7.0, 1e-6);
    EXPECT_DOUBLE_EQ(x_at(*boot, 0), boot_start);
    std::filesystem::remove(path);
}

TEST(LogBrowserPanel, McapEpochTimestampsKeepPrecision)
{
    const std::string path = temp_path("epoch.mcap");
    {
        mcap::McapWriter        writer;
        mcap::McapWriterOptions opts("spectra-test");
        opts.compression = mcap::Compression::None;
        ASSERT_TRUE(writer.open(path, opts).ok());
        mcap::Schema schema("Value", "jsonschema", "{}");
        writer.addSchema(schema);
        mcap::Channel ch("/value", "json", schema.id);
        writer.addChannel(ch);
        for (int i = 0; i < 4; ++i)
        {
            const std::string json = "{\"v\": " + std::to_string(i) + "}";
            mcap::Message     m;
            m.channelId   = ch.id;
            m.sequence    = 0;
            m.logTime     = 1'700'000'000'123'000'000ull + static_cast<uint64_t>(i) * 1'000'000ull;
            m.publishTime = m.logTime;
            m.data        = reinterpret_cast<const std::byte*>(json.data());
            m.dataSize    = json.size();
            ASSERT_TRUE(writer.write(m).ok());
        }
        writer.close();
    }

    // The hooks of a read on a worker thread.
    {
        std::atomic<uint64_t>        bytes{0};
        std::atomic<bool>            cancel{false};
        spectra::logs::McapLogReader reader;
        reader.set_load_hooks({&bytes, &cancel});
        EXPECT_TRUE(reader.open(path));
        EXPECT_EQ(bytes, std::filesystem::file_size(path));
        cancel = true;
        EXPECT_FALSE(reader.open(path));
        EXPECT_EQ(reader.last_error(), "cancelled");
    }

    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    Figure      fig({.width = 640, .height = 480});
    Axes&       ax   = fig.subplot(1, 1, 1);
    LineSeries* line = panel.plot_field(panel.files()[0].id, 0, &ax);
    ASSERT_NE(line, nullptr) << panel.status();
    // QA S1-21: the X axis reads seconds from the first message, as for a
    // ULog, not Unix time with a "+1.7x10^9" offset; the axes keep the start.
    EXPECT_DOUBLE_EQ(ax.xaxis_time_origin(), 1'700'000'000.123);
    EXPECT_NEAR(x_at(*line, 0), 0.0, 1e-9);
    EXPECT_LT(ax.x_limits().max, 1.0);
    // As a layout has it: the axes hold empty series that are filled later.
    EXPECT_EQ(line->data_binding(), "log:///value.v?file=" + spectra::ui::logs::log_source(path));
    Figure      layout({.width = 640, .height = 480});
    Axes&       filled = layout.subplot(1, 1, 1);
    LineSeries& first  = filled.line();
    LineSeries& second = filled.line();
    const auto  source = *spectra::parse_data_binding(line->data_binding());
    EXPECT_EQ(panel.fill_series(source, filled, first), "");
    EXPECT_EQ(panel.fill_series(source, filled, second), "");
    EXPECT_DOUBLE_EQ(filled.xaxis_time_origin(), ax.xaxis_time_origin());
    EXPECT_NEAR(x_at(second, 3), 0.003, 1e-6);

    // 1 ms steps on top of ~1.7e9 s survive (float alone would round to 128 s).
    for (size_t i = 0; i < 4; ++i)
        EXPECT_NEAR(ax.xaxis_time_origin() + x_at(*line, i),
                    1'700'000'000.123 + 0.001 * static_cast<double>(i),
                    1e-6);
    std::filesystem::remove(path);
}
#endif

TEST(LogBrowserPanel, DrawsWithImGui)
{
    spectra::ui::ThemeManager theme;   // the panel takes its colours from the theme
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    LogBrowserPanel panel;
    panel.set_visible(true);
    for (int frame = 0; frame < 2; ++frame)   // empty state
    {
        ImGui::NewFrame();
        panel.draw();
        ImGui::Render();
    }
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    for (const char* filter : {"", "gyro", "no-such-field"})   // tree, filtered, no match
    {
        panel.set_filter(filter);
        ImGui::NewFrame();
        panel.draw();
        ImGui::Render();
    }
    EXPECT_STREQ(panel.filter(), "no-such-field");
    // The search runs when its text changes, not on every frame.
    panel.set_filter("gyro");
    ImGui::NewFrame();
    panel.draw();
    ImGui::Render();
    EXPECT_EQ(panel.files()[0].matches_for, "gyro");
    EXPECT_FALSE(panel.files()[0].matches.empty());
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
    EXPECT_EQ(panel.files().size(), 1u);
}

// ─── File views (plugins) ────────────────────────────────────────────────────

namespace
{

// Counts what the panel asks of it.
struct FakeView final : spectra::ui::logs::LogFileView
{
    int* draws   = nullptr;
    int* plotted = nullptr;
    int* updates = nullptr;
    int* deleted = nullptr;
    ~FakeView() override
    {
        if (deleted)
            ++*deleted;
    }
    void draw(Figure*) override { ++*draws; }
    void field_plotted(Axes&, LineSeries&, const spectra::logs::LogField&) override { ++*plotted; }
    void update_figure(Figure&) override { ++*updates; }
};

}   // namespace

TEST(LogBrowserPanel, PluginFileViewsReplaceTheFieldTree)
{
    int draws = 0, plotted = 0, updates = 0, deleted = 0, offered = 0;

    LogBrowserPanel panel;
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    const uint32_t first = panel.files()[0].id;
    EXPECT_EQ(panel.file_view(first), nullptr);
    EXPECT_NE(panel.status().find("spectra-px4"), std::string::npos) << panel.status();

    // Offered the files open now and those opened later; null declines.
    bool       decline = false;
    const auto id      = panel.add_file_view(
        [&](LogBrowserPanel& p, const spectra::ui::logs::LogFileInfo& f)
            -> std::unique_ptr<spectra::ui::logs::LogFileView>
        {
            ++offered;
            EXPECT_EQ(&p, &panel);
            EXPECT_NE(f.reader, nullptr);
            EXPECT_EQ(f.name, "px4_fixture.ulg");
            if (decline)
                return nullptr;
            auto v     = std::make_unique<FakeView>();
            v->draws   = &draws;
            v->plotted = &plotted;
            v->updates = &updates;
            v->deleted = &deleted;
            return v;
        });
    EXPECT_EQ(offered, 1);
    ASSERT_NE(panel.file_view(first), nullptr);
    EXPECT_EQ(panel.status().find("spectra-px4"), std::string::npos) << panel.status();
    EXPECT_EQ(panel.status().rfind("Opened px4_fixture.ulg (", 0), 0u) << panel.status();

    // A plain field plotted from the tree (or the data sidebar) is reported.
    Figure fig({.width = 640, .height = 480});
    ASSERT_NE(panel.plot_field(first, 0, &fig.subplot(1, 1, 1)), nullptr);
    EXPECT_EQ(plotted, 1);
    panel.update_figure(fig);
    EXPECT_EQ(updates, 1);

    // The view draws the file instead of the tree.
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
    ImGui::NewFrame();
    panel.draw(&fig);
    ImGui::Render();
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
    EXPECT_EQ(draws, 1);

    // Reopening makes a new view; a declined file keeps the tree.
    decline = true;
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    EXPECT_EQ(deleted, 1);
    EXPECT_EQ(panel.file_view(panel.files()[0].id), nullptr);
    decline = false;
    ASSERT_TRUE(panel.open_file(fixture_ulog()));
    ASSERT_NE(panel.file_view(panel.files()[0].id), nullptr);

    // Removing the factory drops its views.
    panel.remove_file_view(id);
    EXPECT_EQ(deleted, 2);
    EXPECT_EQ(panel.file_view(panel.files()[0].id), nullptr);
}

// A window the shell docks stays docked (its default position would undock it).
TEST(LogBrowserPanel, DocksWhereTheShellPutsIt)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    spectra::ui::logs::LogBrowserPanel panel;
    panel.set_visible(true);
    for (int frame = 0; frame < 3; ++frame)
    {
        ImGui::NewFrame();
        const ImGuiID space = ImGui::DockSpaceOverViewport();
        if (frame == 0)
        {
            // A node split off in the same frame, as the shell does: it has no
            // host window yet, so the panel's position flags are still unused
            // in the next frame.
            ImGuiID       rest = 0;
            const ImGuiID left =
                ImGui::DockBuilderSplitNode(space, ImGuiDir_Left, 0.3f, nullptr, &rest);
            ImGui::DockBuilderFinish(space);
            ImGui::SetNextWindowDockID(left, ImGuiCond_Always);
        }
        panel.draw(nullptr);
        ImGui::Render();
    }
    const ImGuiWindow* window = ImGui::FindWindowByName("Log Browser");
    EXPECT_TRUE(window != nullptr && window->DockId != 0);
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}
