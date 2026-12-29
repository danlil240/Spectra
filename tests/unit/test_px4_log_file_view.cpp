// Unit tests for the PX4 add-on's view of a ULog in the Log Browser
// (Px4LogFileView): flight modes and events on its plots, derived signals,
// drags from the ULog panel, presets, CSV export, seeking.

#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/logs/px4_presets.hpp"
#include "adapters/px4/logs/px4_session.hpp"
#include "adapters/px4/ui/px4_log_file_view.hpp"
#include "adapters/px4/ui/px4_log_playhead.hpp"
#include "adapters/px4/ui/px4_ulog_binding.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/logs/log_plots.hpp"
#include "ui/overlay/canvas_overlay_layer.hpp"
#include "ui/theme/theme.hpp"
#include "core/data_binding.hpp"
#include "ulog_builder.hpp"

using spectra::Axes;
using spectra::Figure;
using spectra::LineSeries;
using spectra::px4::find_px4_file_view;
using spectra::px4::Px4LogFileView;
using spectra::ui::logs::LogBrowserPanel;

namespace
{

std::string fixture_ulog()
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg";
}

std::string temp_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_px4_view_" + name)).string();
}

// Series that are fields: a ULog's flight-mode bands and event lines are
// reference lines.
size_t field_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (!s->is_reference_line())
            ++n;
    return n;
}

}   // namespace

namespace
{

// battery_status at 1..4 s; vehicle_status with three modes (Manual, Position,
// Hold), armed at 3 s and disarmed at 4 s.
// `delay_s` moves the whole flight later.
std::string write_flight_ulog(const std::string& name, uint64_t delay_s = 0)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v;float current_a");
    builder.add_format(
        "vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_status");
    const uint8_t nav[4] = {0, 2, 2, 4};
    const uint8_t arm[4] = {1, 1, 2, 1};
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const float    bat[2] = {12.0f - 0.1f * static_cast<float>(i), 5.0f};
        const uint8_t  st[3]  = {nav[i - 1], arm[i - 1], 0};
        const uint64_t t      = (i + delay_s) * 1000000;
        builder.add_data(1, t, reinterpret_cast<const uint8_t*>(bat), sizeof(bat));
        builder.add_data(2, t, st, sizeof(st));
    }
    return builder.write_to_file(temp_path(name + ".ulg"));
}

// Those that are shown.
size_t band_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (s->visible() && dynamic_cast<const spectra::BandSeries*>(s.get()))
            ++n;
    return n;
}

size_t event_line_count(const Axes& ax)
{
    size_t n = 0;
    for (const auto& s : ax.series())
        if (s->visible() && s->is_reference_line()
            && !dynamic_cast<const spectra::BandSeries*>(s.get()))
            ++n;
    return n;
}

// The fields on `ax`, in drawing order.
std::vector<LineSeries*> fields_of(Axes& ax)
{
    std::vector<LineSeries*> out;
    for (const auto& s : ax.series())
        if (auto* line = dynamic_cast<LineSeries*>(s.get()); line && !s->is_reference_line())
            out.push_back(line);
    return out;
}

double first_x(const LineSeries& s)
{
    return s.x_offset() + s.x_data()[0];
}

std::vector<spectra::px4::SubplotGroup> spectra_groups(const char* preset)
{
    spectra::px4::Px4Session s;
    std::string              error;
    EXPECT_TRUE(s.from_json_text(spectra::px4::find_builtin_preset(preset)->json, error)) << error;
    return s.groups;
}

class Px4LogFileViewTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        const std::string name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
        path_                  = write_flight_ulog(name);
        presets_dir_           = temp_path(name + "_presets");
        std::filesystem::remove_all(presets_dir_);
        panel_.add_file_view(spectra::px4::make_ulog_file_view_factory(presets_dir_));
        ASSERT_TRUE(panel_.open_file(path_)) << panel_.status();
        id_   = panel_.files().front().id;
        view_ = find_px4_file_view(panel_, id_);
        ASSERT_NE(view_, nullptr);
        panel_.set_figure_factory(
            [this](const std::string& title) -> Figure*
            {
                titles_.push_back(title);
                figures_.push_back(std::make_unique<Figure>(spectra::FigureConfig{}));
                return figures_.back().get();
            });
    }
    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
        std::filesystem::remove_all(presets_dir_, ec);
    }

    std::string layout_json(const Figure& figure) const
    {
        spectra::px4::Px4Session s;
        s.groups = view_->layout_of(figure);
        return s.to_json_text();
    }

    LogBrowserPanel                      panel_;
    std::string                          path_;
    std::string                          presets_dir_;
    uint32_t                             id_   = 0;
    Px4LogFileView*                      view_ = nullptr;
    std::vector<std::string>             titles_;
    std::vector<std::unique_ptr<Figure>> figures_;
};

}   // namespace

TEST_F(Px4LogFileViewTest, AULogGetsThePx4View)
{
    EXPECT_EQ(view_->file_id(), id_);
    EXPECT_EQ(view_->presets_dir(), presets_dir_);
    EXPECT_EQ(view_->log().timeline().spans.size(), 3u);
    EXPECT_TRUE(view_->log().fields().has_field("battery_status", 0, "voltage_v"));
}

TEST_F(Px4LogFileViewTest, FieldsComeWithFlightModesAndEventsThatToggle)
{
    Figure fig;
    Axes&  ax   = fig.subplot(1, 1, 1);
    auto*  line = view_->plot_field("battery_status", "voltage_v", 0, &ax);
    ASSERT_NE(line, nullptr) << panel_.status();
    EXPECT_EQ(line->label(), "battery_status.voltage_v");
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    EXPECT_EQ(field_count(ax), 1u);
    EXPECT_EQ(band_count(ax), 3u);
    const size_t events = view_->log().timeline().events.size();
    EXPECT_GE(events, 2u);   // armed, disarmed
    EXPECT_EQ(event_line_count(ax), events);

    // A second field on the same axes does not add the decorations again.
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    EXPECT_EQ(field_count(ax), 2u);
    EXPECT_EQ(band_count(ax), 3u);

    // The toggles apply when the figure is next on screen.  The marks stay on the plot, as to
    // make and free hundreds of them holds the window.
    auto&                 view = view_->log();
    std::vector<uint64_t> ids;
    for (const auto& s : ax.series())
        ids.push_back(s->instance_id());
    view.set_show_modes(false);
    panel_.update_figure(fig);
    EXPECT_EQ(band_count(ax), 0u);
    EXPECT_EQ(event_line_count(ax), events);
    view.set_show_events(false);
    panel_.update_figure(fig);
    EXPECT_EQ(event_line_count(ax), 0u);
    view.set_show_modes(true);
    view.set_show_events(true);
    panel_.update_figure(fig);
    EXPECT_EQ(band_count(ax), 3u);
    EXPECT_EQ(event_line_count(ax), events);
    EXPECT_EQ(field_count(ax), 2u);
    std::vector<uint64_t> after;
    for (const auto& s : ax.series())
        after.push_back(s->instance_id());
    EXPECT_EQ(after, ids);

    // The bands follow the Y range.
    ax.ylim(-1000.0, 1000.0);
    panel_.update_figure(fig);
    for (const auto& s : ax.series())
    {
        if (auto* band = dynamic_cast<const spectra::BandSeries*>(s.get()))
        {
            EXPECT_LE(static_cast<double>(band->lower_values()[0]), -1000.0);
        }
    }

    EXPECT_EQ(view_->plot_field("battery_status", "nope", 0, &ax), nullptr);
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(find_px4_file_view(panel_, id_ + 100), nullptr);
}

// Voltage over current has no time on x: no flight modes, events or time shift.
TEST_F(Px4LogFileViewTest, AFieldOverAnotherGetsNoMarks)
{
    Figure      fig;
    Axes&       ax     = fig.subplot(1, 1, 1);
    const auto* reader = panel_.find_file(id_)->reader.get();
    const auto  x      = reader->find_field("battery_status", "voltage_v");
    const auto  y      = reader->find_field("battery_status", "current_a");
    ASSERT_TRUE(x && y);
    auto* line = panel_.plot_xy(id_, *x, *y, &ax);
    ASSERT_NE(line, nullptr) << panel_.status();
    const double at = first_x(*line);
    panel_.update_figure(fig);
    view_->set_time_origin(spectra::px4::TimeOrigin::LogStart);
    panel_.update_figure(fig);
    EXPECT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(first_x(*line), at);
    EXPECT_EQ(ax.xlabel(), "battery_status/voltage_v");

    EXPECT_EQ(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(ax.series().size(), 1u);
}

TEST(Px4LogFileView, DerivedSignalsAreFieldsOfTheLog)
{
    LogBrowserPanel panel;
    panel.add_file_view(spectra::px4::make_ulog_file_view_factory(temp_path("no_presets")));
    ASSERT_TRUE(panel.open_file(fixture_ulog())) << panel.status();
    Px4LogFileView* view = find_px4_file_view(panel, panel.files().front().id);
    ASSERT_NE(view, nullptr);
    const auto fields = view->log().fields().topic_fields("vehicle_attitude");
    EXPECT_NE(std::find(fields.begin(), fields.end(), "roll_deg"), fields.end());

    Figure fig;
    Axes&  ax   = fig.subplot(1, 1, 1);
    auto*  line = view->plot_field("vehicle_attitude", "roll_deg", 0, &ax);
    ASSERT_NE(line, nullptr) << panel.status();
    EXPECT_EQ(line->y_data().size(), 10u);
}

TEST_F(Px4LogFileViewTest, DroppedFieldOrTopicPlots)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);

    auto payload      = spectra::px4::make_field_drag_payload("battery_status", "voltage_v");
    payload.source_id = id_;
    EXPECT_EQ(view_->plot_payload(payload, &ax), 1u);
    EXPECT_EQ(field_count(ax), 1u);

    // A whole topic: every field it has.
    auto topic      = spectra::px4::make_field_drag_payload("battery_status", "");
    topic.source_id = id_;
    EXPECT_GE(view_->plot_payload(topic, &ax), 2u);
    EXPECT_GE(field_count(ax), 3u);

    // A payload of a live channel plots nothing.
    auto live      = spectra::px4::make_field_drag_payload("HEARTBEAT", "type", -1, true);
    live.source_id = id_;
    EXPECT_EQ(view_->plot_payload(live, &ax), 0u);
}

// A dropped field goes away with undo, its flight modes with it, and comes back with redo as a
// line the log still knows.
TEST_F(Px4LogFileViewTest, AddingToAPlotCanBeUndone)
{
    Figure               fig;
    Axes&                ax = fig.subplot(1, 1, 1);
    spectra::UndoManager undo;
    panel_.set_edit_recorder(
        [&](const Figure*,
            const Axes*,
            const std::string&           label,
            const std::function<void()>& change)
        { spectra::ui::logs::edit_plots(undo, panel_, fig, [&] { return &fig; }, label, change); });

    auto payload      = spectra::px4::make_field_drag_payload("battery_status", "voltage_v");
    payload.source_id = id_;
    ASSERT_EQ(view_->plot_payload(payload, &ax), 1u);
    panel_.update_figure(fig);
    EXPECT_EQ(band_count(ax), 3u);
    ASSERT_EQ(undo.undo_count(), 1u);
    EXPECT_EQ(undo.undo_description(), "Plot field");

    ASSERT_TRUE(undo.undo());
    panel_.update_figure(fig);
    EXPECT_TRUE(ax.series().empty());

    // The time origin changed meanwhile.
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));
    ASSERT_TRUE(undo.redo());
    panel_.update_figure(fig);
    ASSERT_EQ(field_count(ax), 1u);
    EXPECT_EQ(band_count(ax), 3u);
    LineSeries* line = fields_of(ax).front();
    ASSERT_NE(view_->log().plotted_field(line), nullptr);
    EXPECT_NEAR(first_x(*line), -2.0, 1e-6);   // logged at 1 s, armed at 3 s
    EXPECT_EQ(line->y_data().size(), 4u);
    EXPECT_FLOAT_EQ(line->y_data()[0] + static_cast<float>(line->y_offset()), 11.9f);

    // A subplot made for it goes too.
    std::string error;
    ASSERT_TRUE(view_->add_formula("", "battery_status.voltage_v * 2", &fig, error)) << error;
    panel_.update_figure(fig);
    ASSERT_EQ(fig.axes().size(), 2u);
    ASSERT_TRUE(undo.undo());
    panel_.update_figure(fig);
    EXPECT_EQ(fig.axes().size(), 1u);
    EXPECT_EQ(field_count(*fig.axes().front()), 1u);
}

// The Timeline runs over the time of the log, not from 0 to 10 s, and is given back after it.
TEST(Px4LogPlayhead, TheTimelineRunsOverTheLog)
{
    spectra::TimelineEditor         timeline;
    spectra::px4::Px4LogPlayhead    playhead;
    const auto                      text = [](double t) { return std::to_string(std::lround(t)); };
    const spectra::px4::Px4TimeSpan span{100.0, 246.0};

    auto shown = playhead.update(timeline, 1, span, 90.0, text);
    ASSERT_TRUE(shown);
    EXPECT_FLOAT_EQ(timeline.duration(), 146.0f);
    EXPECT_FLOAT_EQ(timeline.view_end(), 146.0f);
    EXPECT_DOUBLE_EQ(shown->t, 100.0);
    EXPECT_FALSE(shown->moved);
    EXPECT_EQ(timeline.time_text(46.0f), "56");   // the plots start at 90 s
    EXPECT_TRUE(timeline.recorded());
    timeline.set_playback_speed(20.0f);

    timeline.scrub_to(50.0f);
    shown = playhead.update(timeline, 1, span, 90.0, text);
    ASSERT_TRUE(shown);
    EXPECT_NEAR(shown->t, 150.0, 1e-4);
    EXPECT_TRUE(shown->moved);
    shown = playhead.update(timeline, 1, span, 90.0, text);
    EXPECT_FALSE(shown->moved);

    // Another log starts at its own beginning; without one the timeline is as before.
    shown = playhead.update(timeline, 2, spectra::px4::Px4TimeSpan{5.0, 25.0}, 0.0, text);
    ASSERT_TRUE(shown);
    EXPECT_DOUBLE_EQ(shown->t, 5.0);
    EXPECT_FALSE(playhead.update(timeline, 2, std::nullopt, 0.0, text));
    EXPECT_FLOAT_EQ(timeline.duration(), 10.0f);
    EXPECT_EQ(timeline.time_text(1.0f), "1.00s");
    EXPECT_FALSE(timeline.recorded());
    EXPECT_FLOAT_EQ(timeline.playback_speed(), 1.0f);
}

// The Timeline shows the same flight modes and events as the plots, in the same colours.
TEST_F(Px4LogFileViewTest, TheTimelineHasTheMarksOfThePlots)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    EXPECT_TRUE(spectra::px4::timeline_marks(view_->log(), fig).empty());
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    panel_.update_figure(fig);

    const auto& timeline = view_->log().timeline();
    const auto  span     = spectra::px4::px4_log_time_span(view_->log().fields().reader());
    ASSERT_TRUE(span);
    auto marks = spectra::px4::timeline_marks(view_->log(), fig);
    ASSERT_EQ(marks.size(),
              timeline.spans.size() + timeline.dropouts.size() + timeline.events.size());
    EXPECT_EQ(marks[1].name, timeline.spans[1].name);
    EXPECT_NEAR(marks[1].t0, timeline.spans[1].t0 - span->first_s, 1e-3);
    EXPECT_NEAR(marks[1].t1, timeline.spans[1].t1 - span->first_s, 1e-3);
    EXPECT_NEAR(marks.back().t0, timeline.events.back().t - span->first_s, 1e-3);
    EXPECT_EQ(marks.back().t0, marks.back().t1);
    EXPECT_EQ(marks.back().name, timeline.events.back().text);

    view_->log().set_show_events(false);
    panel_.update_figure(fig);
    marks = spectra::px4::timeline_marks(view_->log(), fig);
    EXPECT_EQ(marks.size(), timeline.spans.size());
}

TEST_F(Px4LogFileViewTest, ThePlotsFollowThePlayheadOutOfView)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ax.xlim(1.0, 2.0);
    view_->log().follow(fig, 1.5);
    EXPECT_NEAR(ax.x_limits().min, 1.0, 1e-9);
    view_->log().follow(fig, 3.5);
    EXPECT_NEAR(ax.x_limits().min, 3.0, 1e-9);
    EXPECT_NEAR(ax.x_limits().max, 4.0, 1e-9);
}

TEST_F(Px4LogFileViewTest, PresetDrawsIntoANewFigure)
{
    const auto names = view_->preset_names();
    ASSERT_GE(names.size(), 7u);
    EXPECT_EQ(names.front(), "Flight Overview");

    ASSERT_TRUE(view_->apply_preset("Power")) << panel_.status();
    ASSERT_EQ(figures_.size(), 1u);
    EXPECT_EQ(titles_.front(), "Power");
    Figure& fig = *figures_.front();
    ASSERT_EQ(fig.axes().size(), 1u);
    Axes& ax = *fig.axes().front();
    EXPECT_EQ(band_count(ax), 3u);   // the time subplot is decorated
    ASSERT_NE(ax.twin(), nullptr);

    // A preset this log has nothing of creates no figure.
    EXPECT_FALSE(view_->apply_preset("GPS / EKF Health"));
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(figures_.size(), 1u);
    EXPECT_FALSE(view_->apply_preset("No Such Preset"));
    EXPECT_EQ(figures_.size(), 1u);
}

TEST_F(Px4LogFileViewTest, SavedPresetsAreListedAndApplied)
{
    std::filesystem::create_directories(presets_dir_);
    std::ofstream(std::filesystem::path(presets_dir_) / "My battery.json")
        << R"({"version":1,"groups":[{"title":"Volts","fields":[
             {"topic":"battery_status","field":"voltage_v"}]}]})";

    const auto names = view_->preset_names();
    EXPECT_EQ(names.back(), "My battery");
    ASSERT_TRUE(view_->apply_preset("My battery")) << panel_.status();
    ASSERT_EQ(figures_.size(), 1u);
    ASSERT_EQ(figures_.front()->axes().size(), 1u);
    EXPECT_EQ(figures_.front()->axes().front()->title(), "Volts");
}

TEST_F(Px4LogFileViewTest, CsvExportWritesThePlottedFields)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);

    const std::string csv = temp_path("px4_export.csv");
    ASSERT_TRUE(view_->export_csv(fig, csv)) << panel_.status();
    std::ifstream     in(csv);
    std::stringstream ss;
    ss << in.rdbuf();
    in.close();
    std::filesystem::remove(csv);
    const std::string text = ss.str();
    EXPECT_EQ(text.substr(0, text.find('\n')),
              "time_s,battery_status.voltage_v,battery_status.current_a");
    EXPECT_NE(text.find("\n1.000000,"), std::string::npos);   // boot time, as plotted
    EXPECT_NE(text.find("11.9"), std::string::npos);

    // Another time origin and a converted field: the file is what the plot shows,
    // and a line that is not of this log is named.
    std::string                          error;
    spectra::px4::Px4LogView::FieldStyle style;
    style.scale = 180.0 / 3.14159265358979323846;
    Figure turned;
    Axes&  tax = turned.subplot(1, 1, 1);
    ASSERT_NE(view_->log().plot_field(tax, "battery_status", "current_a", 0, error, style), nullptr)
        << error;
    tax.line().label("roll (live)");
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::LogStart));
    ASSERT_TRUE(view_->export_csv(turned, csv)) << panel_.status();
    EXPECT_NE(panel_.status().find("left out: roll (live)"), std::string::npos) << panel_.status();
    std::ifstream in2(csv);
    std::string   header;
    std::string   row;
    std::getline(in2, header);
    std::getline(in2, row);
    in2.close();
    std::filesystem::remove(csv);
    EXPECT_EQ(header, "time_s,battery_status.current_a [deg]");
    EXPECT_EQ(row.substr(0, 9), "0.000000,");
    EXPECT_NEAR(std::stod(row.substr(9)), 5.0 * style.scale, 1e-3);

    // Nothing of this log in the figure: an error, and no file.
    Figure empty;
    empty.subplot(1, 1, 1);
    EXPECT_FALSE(view_->export_csv(empty, csv));
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_FALSE(std::filesystem::exists(csv));
}

// A saved layout names the source of each line; a formula has none.
TEST_F(Px4LogFileViewTest, ALineOfTheLogCanBeFoundAgain)
{
    Figure      fig;
    LineSeries* line = view_->plot_field("battery_status", "voltage_v", 0, &fig.subplot(1, 1, 1));
    ASSERT_NE(line, nullptr);
    const auto b = spectra::parse_data_binding(line->data_binding());
    ASSERT_TRUE(b.has_value()) << line->data_binding();
    EXPECT_EQ(b->scheme, spectra::BindingScheme::Ulog);

    spectra::px4::Px4UlogBindingProvider provider([this] { return view_->log().fields(); });
    LineSeries                           again;
    ASSERT_EQ(provider.bind_ulog(b->source, b->field, again).status, spectra::BindingStatus::Bound);
    EXPECT_TRUE(std::ranges::equal(again.y_data(), line->y_data()));
    EXPECT_TRUE(std::ranges::equal(again.x_data(), line->x_data()));

    // With its factor: a layout draws the altitude up, and the CSV of it has it up.
    std::string                          error;
    spectra::px4::Px4LogView::FieldStyle style;
    style.scale  = -1.0;
    Axes& scaled = fig.subplot(2, 1, 2);
    line         = view_->log().plot_field(scaled, "battery_status", "current_a", 0, error, style);
    ASSERT_NE(line, nullptr) << error;
    EXPECT_EQ(line->data_binding(),
              "ulog://battery_status.current_a?steps=Scale:-1&file="
                  + spectra::ui::logs::log_source(path_));
    Figure      layout;
    LineSeries& filled = layout.subplot(1, 1, 1).line();
    filled.set_data_binding(line->data_binding());
    view_->log().filled(filled, true, "battery_status", "current_a", 0);
    panel_.update_figure(layout);
    ASSERT_NE(view_->log().plotted_field(&filled), nullptr);
    EXPECT_EQ(view_->log().plotted_field(&filled)->scale, -1.0);
}

// A layout holds the curves only: the marks come with the log that fills them,
// and go when another log does.
TEST_F(Px4LogFileViewTest, ALayoutFilledFromTheLogGetsItsMarks)
{
    Figure      fig;
    Axes&       ax   = fig.subplot(1, 2, 1);
    Axes&       fft  = fig.subplot(1, 2, 2);
    LineSeries& line = ax.line();
    line.set_data_binding("ulog://battery_status.voltage_v");
    fft.line().set_data_binding("ulog://battery_status.voltage_v?steps=FFT:0");
    panel_.update_figure(fig);   // not filled yet
    EXPECT_EQ(ax.series().size(), 1u);

    std::vector<Px4LogFileView*>         views{view_};
    spectra::px4::Px4UlogBindingProvider provider(
        [&] { return views.back()->log().fields(); },
        [&](const spectra::Series& s,
            const std::string&     topic,
            const std::string&     path,
            uint8_t                multi_id)
        {
            for (Px4LogFileView* v : views)
                v->log().filled(s, v == views.back(), topic, path, multi_id);
        });
    const auto fill = [&](Axes& on)
    {
        return provider.bind_ulog("battery_status", "voltage_v", *fields_of(on).at(0)).status
               == spectra::BindingStatus::Bound;
    };
    ASSERT_TRUE(fill(ax) && fill(fft));
    panel_.update_figure(fig);
    EXPECT_EQ(band_count(ax), 3u);
    const size_t events = event_line_count(ax);
    EXPECT_GT(events, 0u);
    EXPECT_EQ(fft.series().size(), 1u);   // no flight modes over a spectrum
    const auto* field = view_->log().plotted_field(&line);
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->topic, "battery_status");

    const std::string other = write_flight_ulog("filled_other", 100);
    ASSERT_TRUE(panel_.open_file(other)) << panel_.status();
    views = {find_px4_file_view(panel_, id_), find_px4_file_view(panel_, panel_.files()[1].id)};
    ASSERT_TRUE(fill(ax));
    panel_.update_figure(fig);
    EXPECT_NEAR(first_x(*fields_of(ax).at(0)), 101.0, 1e-9);
    EXPECT_EQ(band_count(ax), 3u);   // those of the other log only
    EXPECT_EQ(event_line_count(ax), events);
    EXPECT_FALSE(views[0]->log().decorates(ax));
    EXPECT_TRUE(views[1]->log().decorates(ax));
    std::filesystem::remove(other);
}

TEST_F(Px4LogFileViewTest, SeekShowsAndMarksTheTime)
{
    Figure fig;
    Axes&  ax    = fig.subplot(2, 1, 1);
    Axes&  other = fig.subplot(2, 1, 2);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    panel_.update_figure(fig);
    const size_t events = event_line_count(ax);
    ax.xlim(1.0, 2.0);
    other.xlim(100.0, 200.0);
    ASSERT_TRUE(view_->center_on(fig, 1.8));   // in view already: only marked
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 1.0);
    panel_.update_figure(fig);
    EXPECT_EQ(event_line_count(ax), events + 1);
    // A double-click shows the seconds around it.
    ASSERT_TRUE(view_->center_on(fig, 3.0, 0.5));
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 2.5);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 3.5);
    ASSERT_TRUE(view_->center_on(fig, 1.8));
    ax.xlim(1.0, 2.0);
    ASSERT_TRUE(view_->center_on(fig, 4.0));   // not past the end of the log
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 3.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 4.0);
    panel_.update_figure(fig);
    EXPECT_EQ(event_line_count(ax), events + 1);     // one mark at a time
    EXPECT_DOUBLE_EQ(other.x_limits().min, 100.0);   // not a plot of this log

    Figure none;
    none.subplot(1, 1, 1);
    EXPECT_FALSE(view_->center_on(none, 10.0));

    // Times of the log, also when the plots count from the arming at 3 s.
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));
    panel_.update_figure(fig);
    ASSERT_TRUE(view_->center_on(fig, 2.0));   // was 3 to 4 s, now 0 to 1 s after arming
    EXPECT_NEAR(ax.x_limits().min, -1.5, 1e-9);
    EXPECT_NEAR(ax.x_limits().max, -0.5, 1e-9);
}

TEST_F(Px4LogFileViewTest, DrawsTheULogViewWithImGui)
{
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

    Figure fig;
    ASSERT_TRUE(panel_.open_file(fixture_ulog()));   // two logs: fixed-height panels
    for (Figure* f : {static_cast<Figure*>(nullptr), &fig, &fig})
    {
        ImGui::NewFrame();
        panel_.draw(f);
        ImGui::Render();
    }
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
    EXPECT_EQ(panel_.files().size(), 2u);
}

// QA S1-18: the rail's Log Browser opened at 380x480 over the plot, too narrow
// for the ULog tabs (cut to "Metad..." / "Param...") and about three rows tall.
TEST_F(Px4LogFileViewTest, OpensWideAndTallEnoughForTheULogTabs)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1500.0f, 950.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    panel_.set_visible(true);
    Figure fig;
    for (int i = 0; i < 2; ++i)
    {
        ImGui::NewFrame();
        panel_.draw(&fig);
        ImGui::Render();
    }
    const ImGuiWindow* w = ImGui::FindWindowByName("Log Browser");
    ASSERT_NE(w, nullptr);
    EXPECT_GE(w->Size.x, 500.0f);
    EXPECT_GE(w->Size.y, 600.0f);
    EXPECT_LE(w->Pos.y + w->Size.y, io.DisplaySize.y);
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}

namespace
{
// An ImGui context without a window, for as long as it lives.
struct Headless
{
    Headless(float w, float h)
    {
        spectra::ui::ThemeManager::set_current(&theme);
        ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(w, h);
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
    }
    ~Headless()
    {
        ImGui::DestroyContext();
        spectra::ui::ThemeManager::set_current(nullptr);
    }
    spectra::ui::ThemeManager theme;
};

// Frames of `figure` shown `width` wide.
void show_figure(LogBrowserPanel& panel, Figure& figure, float width)
{
    for (int frame = 0; frame < 5; ++frame)
    {
        ImGui::NewFrame();
        spectra::ui::set_figure_area(&figure, {0.0f, 0.0f, width, 700.0f});
        panel.update_figure(figure);
        ImGui::EndFrame();
    }
}

// Child windows of this frame with this name, whatever they are in.
std::vector<const ImGuiWindow*> windows_named(const std::string& name)
{
    std::vector<const ImGuiWindow*> out;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
    {
        const std::string full(w->Name);
        const size_t      own = full.rfind('/');
        if (w->Active && own != std::string::npos && full.compare(own + 1, name.size(), name) == 0)
            out.push_back(w);
    }
    return out;
}
}   // namespace

// Beside two columns of plots the legends take half of a narrow canvas.
TEST_F(Px4LogFileViewTest, APresetHasOneColumnOnANarrowCanvas)
{
    const Headless  imgui(1600.0f, 900.0f);
    Px4LogFileView* view = find_px4_file_view(panel_, id_);
    ASSERT_NE(view, nullptr);
    std::vector<spectra::px4::SubplotGroup> groups;
    for (const char* title : {"A", "B", "C", "D"})
    {
        spectra::px4::SubplotGroup g;
        g.title = title;
        spectra::px4::AutoPlotField f;
        f.topic = "battery_status";
        f.field = "voltage_v";
        g.fields.push_back(f);
        groups.push_back(g);
    }
    ASSERT_TRUE(view->draw_layout("Narrow", groups)) << panel_.status();
    Figure& narrow = *figures_.back();
    ASSERT_EQ(narrow.grid_cols(), 2);
    show_figure(panel_, narrow, 890.0f);
    EXPECT_EQ(narrow.grid_cols(), 1);
    EXPECT_EQ(narrow.grid_rows(), 4);
    // Only once: the grid is the user's from then on.
    narrow.set_grid(2, 2);
    show_figure(panel_, narrow, 890.0f);
    EXPECT_EQ(narrow.grid_cols(), 2);

    ASSERT_TRUE(view->draw_layout("Wide", groups)) << panel_.status();
    Figure& wide = *figures_.back();
    ASSERT_NE(&wide, &narrow);
    show_figure(panel_, wide, 1400.0f);
    EXPECT_EQ(wide.grid_cols(), 2);
}

// Of two logs the one of the figure on screen is unfolded, and has the height of the panel.
TEST_F(Px4LogFileViewTest, ThePanelShowsTheLogOfTheFigureOnScreen)
{
    const std::string other_path = write_flight_ulog("front_log");
    ASSERT_TRUE(panel_.open_file(other_path)) << panel_.status();
    const uint32_t  other_id = panel_.files().back().id;
    Px4LogFileView* first    = find_px4_file_view(panel_, id_);
    Px4LogFileView* second   = find_px4_file_view(panel_, other_id);
    ASSERT_TRUE(first && second);
    Figure a, b;
    ASSERT_NE(first->plot_field("battery_status", "voltage_v", 0, &a.subplot(1, 1, 1)), nullptr);
    ASSERT_NE(second->plot_field("battery_status", "voltage_v", 0, &b.subplot(1, 1, 1)), nullptr);
    EXPECT_TRUE(first->shows(a) && second->shows(b));
    EXPECT_FALSE(first->shows(b) || second->shows(a));

    const Headless imgui(1000.0f, 900.0f);
    panel_.set_visible(true);
    // The panel of a log is drawn below the header of its section; which one it is shows from
    // where it is.
    const auto unfolded_at = [&](Figure* figure) -> float
    {
        for (int i = 0; i < 3; ++i)
        {
            ImGui::NewFrame();
            panel_.draw(figure);
            ImGui::Render();
        }
        const auto shown = windows_named("##ulog_panel");
        EXPECT_EQ(shown.size(), 1u);
        if (shown.empty())
            return 0.0f;
        EXPECT_GT(shown.front()->Size.y, 200.0f);
        const auto tree = windows_named("##log_tree");
        EXPECT_FALSE(tree.empty());
        if (!tree.empty())
        {
            EXPECT_LE(tree.front()->ScrollMax.y, 0.0f) << "a scroll bar around the log";
        }
        return shown.front()->Pos.y;
    };
    const float opened_last = unfolded_at(&a);
    const float of_a        = unfolded_at(&b);   // still the second one: it shows `b`
    EXPECT_FLOAT_EQ(opened_last, of_a);
    EXPECT_LT(unfolded_at(&a), opened_last);
    EXPECT_FLOAT_EQ(unfolded_at(&b), opened_last);

    // A log that is only compared with is not the one of the figure.
    ASSERT_TRUE(first->set_comparison(other_id, &a));
    EXPECT_TRUE(first->shows(a));
    EXPECT_FALSE(second->shows(a));
    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

// On a small window the buttons take one row and all tabs are there.
TEST_F(Px4LogFileViewTest, ANarrowPanelKeepsRoomForItsTables)
{
    const Headless imgui(1280.0f, 720.0f);
    panel_.set_visible(true);
    panel_.set_status({}, false);
    ImGui::GetStyle().FramePadding = ImVec2(12.0f, 10.0f);   // as Spectra has it
    Figure fig;
    for (int i = 0; i < 4; ++i)
    {
        ImGui::NewFrame();
        ImGui::SetWindowSize("Log Browser", ImVec2(300.0f, 560.0f));
        panel_.draw(&fig);
        ImGui::Render();
    }
    const auto shown = windows_named("##ulog_panel");
    ASSERT_EQ(shown.size(), 1u);
    EXPECT_LE(shown.front()->Size.x, 300.0f);
    EXPECT_GT(shown.front()->Size.y, 320.0f);
    auto& bars = ImGui::GetCurrentContext()->TabBars;
    ASSERT_EQ(bars.GetAliveCount(), 1);
    const ImGuiTabBar* bar = bars.TryGetMapData(0);
    ASSERT_NE(bar, nullptr);
    EXPECT_EQ(bar->Tabs.Size, 4);
    EXPECT_LE(bar->WidthAllTabsIdeal, bar->BarRect.GetWidth() + 0.5f);
}

TEST_F(Px4LogFileViewTest, OnlyULogsGetTheViewAndRemovingTheFactoryDropsIt)
{
    // The factory declines what is not a ULog (a broken file does not open).
    ASSERT_EQ(panel_.files().size(), 1u);
    const uint64_t second = panel_.add_file_view(spectra::px4::make_ulog_file_view_factory());
    EXPECT_EQ(find_px4_file_view(panel_, id_), view_);   // the first factory keeps its view
    panel_.remove_file_view(second);
    EXPECT_EQ(find_px4_file_view(panel_, id_), view_);
}

// ─── Presets of long logs ────────────────────────────────────────────────

namespace
{
// What the plots of `fig` show: titles, labels, lines with their colours and samples.
std::string contents(const Figure& fig)
{
    std::ostringstream out;
    for (const auto& ax : fig.axes())
    {
        out << ax->title() << '|' << ax->xlabel() << '|' << ax->ylabel() << '\n';
        for (const Axes* holder : std::initializer_list<const Axes*>{ax.get(), ax->twin()})
            for (const auto& s : holder ? holder->series() : ax->series())
            {
                out << "  " << s->label() << ' ' << s->auto_color_index();
                if (const auto* line = dynamic_cast<const LineSeries*>(s.get()))
                    for (const float y : line->y_data())
                        out << ' ' << (std::isnan(y) ? -9999.0f : y);
                out << '\n';
            }
    }
    return out.str();
}
}   // namespace

class Px4LogFileViewLoading : public Px4LogFileViewTest
{
   protected:
    void SetUp() override
    {
        Px4LogFileViewTest::SetUp();
        panel_.set_figure_access(
            [this]
            {
                std::vector<Figure*> all;
                for (const auto& f : figures_)
                    all.push_back(f.get());
                return all;
            },
            [this](const Figure& figure)
            {
                shown_ = &figure;
                return true;
            });
    }
    void finish(Px4LogFileView& view)
    {
        for (int i = 0; view.loading_layouts() && i < 5000; ++i)
        {
            view.poll_layouts();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_FALSE(view.loading_layouts());
    }
    const Figure* shown_ = nullptr;
};

// The subplots are there at once; the lines come later and look as if drawn directly.
TEST_F(Px4LogFileViewLoading, TheLinesComeWhenTheyAreRead)
{
    const char* preset = "Flight Overview";
    panel_.set_background_bytes(std::numeric_limits<uint64_t>::max());
    ASSERT_TRUE(view_->draw_layout(preset, spectra_groups(preset)));
    EXPECT_FALSE(view_->loading_layouts());
    const std::string layout = layout_json(*figures_[0]);

    panel_.set_background_bytes(0);
    ASSERT_TRUE(view_->draw_layout(preset, spectra_groups(preset)));
    ASSERT_TRUE(view_->loading_layouts());
    EXPECT_FALSE(panel_.status_is_error());
    ASSERT_EQ(figures_[1]->axes().size(), figures_[0]->axes().size());
    for (size_t i = 0; i < figures_[1]->axes().size(); ++i)
    {
        EXPECT_EQ(figures_[1]->axes()[i]->title(), figures_[0]->axes()[i]->title());
        EXPECT_EQ(field_count(*figures_[1]->axes()[i]), 0u);
    }
    // The first plot shows the flight modes over the whole log.
    EXPECT_GT(band_count(*figures_[1]->axes()[0]), 0u);
    EXPECT_FALSE(view_->layout_of(*figures_[1]).empty());

    finish(*view_);
    panel_.update_figure(*figures_[0]);
    panel_.update_figure(*figures_[1]);
    EXPECT_EQ(contents(*figures_[1]), contents(*figures_[0]));
    EXPECT_EQ(layout_json(*figures_[1]), layout);
    for (const auto& ax : figures_[1]->axes())
        EXPECT_FALSE(ax->explicit_xlim());
}

// Read at once or in the background: the status line has the same to say, and a saved layout
// draws its states as steps again.
TEST_F(Px4LogFileViewLoading, TheFailsafePresetWithoutFlagsSaysSo)
{
    const char* preset = "Failsafe / Arming";
    for (const uint64_t background_bytes : {std::numeric_limits<uint64_t>::max(), uint64_t{0}})
    {
        panel_.set_background_bytes(background_bytes);
        ASSERT_TRUE(view_->draw_layout(preset, spectra_groups(preset))) << panel_.status();
        EXPECT_EQ(view_->loading_layouts(), background_bytes == 0);
        finish(*view_);
        EXPECT_NE(panel_.status().find("This log has no topic failsafe_flags"), std::string::npos)
            << panel_.status();
        const auto groups = view_->layout_of(*figures_.back());
        ASSERT_EQ(groups.size(), 2u);
        for (const auto& g : groups)
        {
            ASSERT_EQ(g.fields.size(), 1u);   // failsafe; on the right, arming_state
            EXPECT_TRUE(g.fields[0].steps) << g.fields[0].label;
        }
    }
}

// Fields that change count as fields of the log, and without any the figure stays away.
TEST_F(Px4LogFileViewLoading, APresetOfOnlyTheFieldsThatChange)
{
    const auto voltage = [](const char* topic)
    {
        spectra::px4::AutoPlotField f;
        f.topic = topic;
        f.field = "volt*";
        f.label = "*";
        spectra::px4::SubplotGroup g;
        g.fields = {f};
        return std::vector<spectra::px4::SubplotGroup>{g};
    };
    ASSERT_TRUE(view_->draw_layout("Changes", voltage("battery_status"))) << panel_.status();
    finish(*view_);
    ASSERT_EQ(figures_.back()->axes().size(), 1u);
    EXPECT_EQ(field_count(*figures_.back()->axes()[0]), 1u);

    const size_t figures = figures_.size();
    EXPECT_FALSE(view_->draw_layout("Nothing", voltage("vehicle_status")));
    EXPECT_EQ(figures_.size(), figures);
    EXPECT_NE(panel_.status().find("has none of the fields"), std::string::npos) << panel_.status();
}

TEST_F(Px4LogFileViewLoading, AViewChangedMeanwhileIsKept)
{
    panel_.set_background_bytes(0);
    ASSERT_TRUE(view_->apply_preset("Power"));
    figures_[0]->axes_mut()[0]->xlim(1.5, 2.5);
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));   // armed at 3 s
    finish(*view_);
    panel_.update_figure(*figures_[0]);
    const auto xl = figures_[0]->axes()[0]->explicit_xlim();
    ASSERT_TRUE(xl);
    EXPECT_NEAR(xl->min, -1.5, 1e-9);
    EXPECT_NEAR(xl->max, -0.5, 1e-9);
}

TEST_F(Px4LogFileViewLoading, ClosingTheFigureOrTheLogEndsIt)
{
    panel_.set_background_bytes(0);
    ASSERT_TRUE(view_->apply_preset("Power"));
    figures_.clear();
    view_->poll_layouts();
    EXPECT_FALSE(view_->loading_layouts());

    ASSERT_TRUE(view_->apply_preset("Flight Overview"));
    panel_.close_file(id_);
    EXPECT_EQ(panel_.files().size(), 0u);
}

TEST_F(Px4LogFileViewLoading, TheComparedLogCanBeClosedMeanwhile)
{
    const std::string second = write_flight_ulog("compared");
    ASSERT_TRUE(panel_.open_file(second));
    const uint32_t other = panel_.files().back().id;
    ASSERT_TRUE(view_->set_comparison(other, nullptr));
    panel_.set_background_bytes(0);
    ASSERT_TRUE(view_->apply_preset("Power"));
    panel_.close_file(other);
    finish(*view_);
    size_t own = 0;
    for (const auto& ax : figures_[0]->axes())
        own += field_count(*ax);
    EXPECT_GT(own, 0u);
    std::filesystem::remove(second);
}

// The preset menu goes back to the tab that shows the preset, not to another copy of it.
TEST_F(Px4LogFileViewLoading, AnOpenPresetIsShownAgain)
{
    for (const uint64_t limit : {std::numeric_limits<uint64_t>::max(), uint64_t{0}})
    {
        figures_.clear();
        shown_ = nullptr;
        panel_.set_background_bytes(limit);
        ASSERT_TRUE(view_->apply_preset("Power"));
        finish(*view_);
        EXPECT_EQ(shown_, nullptr);
        ASSERT_TRUE(view_->apply_preset("Power"));
        EXPECT_EQ(figures_.size(), 1u);
        EXPECT_EQ(shown_, figures_[0].get());

        // Changed by hand: a new one.
        ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, figures_[0]->axes()[0].get()),
                  nullptr);
        ASSERT_TRUE(view_->apply_preset("Power"));
        finish(*view_);
        EXPECT_EQ(figures_.size(), 2u);
    }
}

// ─── Time origin ─────────────────────────────────────────────────────────

// With UTC the axis shows the time of day as a clock does, and plain seconds after it.
TEST_F(Px4LogFileViewTest, UtcIsShownAsATimeOfDay)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v");
    builder.add_format("vehicle_gps_position:uint64_t timestamp;uint64_t time_utc_usec");
    builder.add_subscription(0, 1, "battery_status");
    builder.add_subscription(0, 2, "vehicle_gps_position");
    for (uint64_t i = 1; i <= 3; ++i)
    {
        const float    v   = 12.0f;
        const uint64_t utc = (1772366400ull + i) * 1000000ull;   // 2026-03-01 12:00:01 ...
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(&v), sizeof(v));
        builder.add_data(2, i * 1000000, reinterpret_cast<const uint8_t*>(&utc), sizeof(utc));
    }
    const std::string path = builder.write_to_file(temp_path("utc.ulg"));
    ASSERT_TRUE(panel_.open_file(path)) << panel_.status();
    Px4LogFileView* view = find_px4_file_view(panel_, panel_.files().back().id);
    ASSERT_NE(view, nullptr);
    Figure figure{spectra::FigureConfig{}};
    Axes&  ax = figure.subplot(1, 1, 1);
    ASSERT_NE(view->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);

    ASSERT_TRUE(view->set_time_origin(spectra::px4::TimeOrigin::Utc)) << panel_.status();
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*fields_of(ax).front()), 12.0 * 3600.0 + 1.0, 1e-6);
    EXPECT_TRUE(ax.xaxis_datetime());
    EXPECT_EQ(ax.xlabel(), "UTC time of day");
    ax.xaxis_datetime(false);   // the user's choice stays
    panel_.update_figure(figure);
    EXPECT_FALSE(ax.xaxis_datetime());

    ax.xaxis_datetime(true);
    ASSERT_TRUE(view->set_time_origin(spectra::px4::TimeOrigin::Boot));
    panel_.update_figure(figure);
    EXPECT_FALSE(ax.xaxis_datetime());
    EXPECT_NEAR(first_x(*fields_of(ax).front()), 1.0, 1e-6);
    std::filesystem::remove(path);
}

TEST_F(Px4LogFileViewTest, TheTimeOriginMovesThePlotsAndKeepsThePartInView)
{
    Figure figure{spectra::FigureConfig{}};
    Axes&  a = figure.subplot(2, 1, 1);
    Axes&  b = figure.subplot(2, 1, 2);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &a), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &b), nullptr);
    b.sharex(a);
    a.xlim(2.0, 4.0);

    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));   // armed at 3 s
    panel_.update_figure(figure);
    for (Axes* ax : {&a, &b})
    {
        EXPECT_NEAR(first_x(*fields_of(*ax).front()), -2.0, 1e-6);
        EXPECT_NEAR(ax->x_limits().min, -1.0, 1e-9);
        EXPECT_NEAR(ax->x_limits().max, 1.0, 1e-9);
        EXPECT_GT(band_count(*ax), 0u);
    }
    // Only the lowest plot of a shared time axis has numbers, and so a label.
    EXPECT_EQ(a.xlabel(), "");
    EXPECT_EQ(b.xlabel(), "Time since arming (s)");
    // Another frame moves nothing further.
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*fields_of(a).front()), -2.0, 1e-6);
    EXPECT_NEAR(a.x_limits().min, -1.0, 1e-9);

    // A field plotted now lands on the same axis.
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &a), nullptr);
    EXPECT_NEAR(first_x(*fields_of(a).back()), -2.0, 1e-6);

    view_->set_manual_offset(0.5);
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*fields_of(a).front()), -2.5, 1e-6);

    view_->set_manual_offset(0.0);
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Boot));
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*fields_of(a).front()), 1.0, 1e-6);
}

TEST_F(Px4LogFileViewTest, ATimeOriginTheLogLacksIsRefused)
{
    EXPECT_FALSE(view_->has_time_origin(spectra::px4::TimeOrigin::Utc));
    EXPECT_FALSE(view_->set_time_origin(spectra::px4::TimeOrigin::Utc));
    EXPECT_NE(panel_.status().find("GPS"), std::string::npos) << panel_.status();
    EXPECT_EQ(view_->time_origin(), spectra::px4::TimeOrigin::Boot);
}

// ─── Comparison ──────────────────────────────────────────────────────────

TEST_F(Px4LogFileViewTest, ASecondLogIsDrawnAgainstTheFirst)
{
    const std::string other_path = write_flight_ulog("second_flight", 10);
    ASSERT_TRUE(panel_.open_file(other_path)) << panel_.status();
    const uint32_t other_id = panel_.files().back().id;
    // The list of open files may have moved the views.
    view_                 = find_px4_file_view(panel_, id_);
    Px4LogFileView* other = find_px4_file_view(panel_, other_id);
    ASSERT_NE(view_, nullptr);
    ASSERT_NE(other, nullptr);

    Figure figure{spectra::FigureConfig{}};
    Axes&  ax = figure.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    const size_t bands = band_count(ax);

    EXPECT_FALSE(view_->set_comparison(id_, &figure));   // with itself
    ASSERT_TRUE(view_->set_comparison(other_id, &figure));
    EXPECT_EQ(view_->comparison(), other);
    // The window is about the first log, though the other was opened last.
    EXPECT_EQ(spectra::px4::main_px4_file(panel_), id_);
    auto lines = fields_of(ax);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[1]->label(), "B: battery_status.voltage_v");
    EXPECT_NEAR(first_x(*lines[1]), 11.0, 1e-6);
    EXPECT_EQ(band_count(ax), bands);   // the flight modes stay those of the first log

    // Each log counts from its own arming.
    ASSERT_TRUE(view_->align_at_arming()) << panel_.status();
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*lines[0]), -2.0, 1e-6);
    EXPECT_NEAR(first_x(*lines[1]), -2.0, 1e-6);

    // Presets draw both.
    ASSERT_TRUE(view_->apply_preset("Power")) << panel_.status();
    size_t compared = 0;
    for (const auto& a : figures_.back()->axes())
        for (LineSeries* s : fields_of(*a))
            if (s->label().rfind("B: ", 0) == 0)
                ++compared;
    EXPECT_GT(compared, 0u);

    ASSERT_TRUE(view_->set_comparison(0, &figure));
    EXPECT_EQ(view_->comparison(), nullptr);
    EXPECT_EQ(spectra::px4::main_px4_file(panel_), other_id);
    EXPECT_EQ(fields_of(ax).size(), 1u);
    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

// The log has one shift in time, that of its lines: the menus, Shift in Time and undo all
// change the same one.
TEST_F(Px4LogFileViewTest, TheShiftOfTheLogIsThatOfItsLines)
{
    Figure figure{spectra::FigureConfig{}};
    Figure hidden{spectra::FigureConfig{}};
    Axes&  ax    = figure.subplot(1, 1, 1);
    auto*  volts = view_->plot_field("battery_status", "voltage_v", 0, &ax);
    auto*  amps  = view_->plot_field("battery_status", "current_a", 0, &hidden.subplot(1, 1, 1));
    ASSERT_NE(volts, nullptr);
    ASSERT_NE(amps, nullptr);
    const double at     = volts->x_offset();
    const auto   band_x = [&]
    {
        const auto bands = view_->log().mode_bands(ax);
        const auto x     = dynamic_cast<const spectra::BandSeries*>(bands.at(0).band)->x_data();
        return bands.at(0).band->x_offset() + x[0];
    };
    const double first_band = band_x();

    view_->set_manual_offset(-1.5);
    EXPECT_DOUBLE_EQ(volts->time_shift(), 1.5);
    EXPECT_DOUBLE_EQ(amps->time_shift(), 1.5);   // not on screen
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*volts), 2.5, 1e-9);
    EXPECT_NEAR(band_x(), first_band + 1.5, 1e-6);
    EXPECT_DOUBLE_EQ(view_->log().time_offset(), -1.5);

    // Set on the lines, as Shift in Time and undo do.
    ax.xlim(0.0, 10.0);
    volts->time_shift(0.25);
    amps->time_shift(0.25);
    panel_.update_figure(figure);
    EXPECT_DOUBLE_EQ(view_->manual_offset(), -0.25);
    EXPECT_DOUBLE_EQ(volts->time_shift(), 0.25);
    EXPECT_DOUBLE_EQ(amps->time_shift(), 0.25);
    EXPECT_NEAR(band_x(), first_band + 0.25, 1e-6);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 0.0);   // the log moves, not the view

    // It adds to the time origin, and to fields plotted later.
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));   // armed at 3 s
    auto* later = view_->plot_field("battery_status", "current_a", 0, &ax);
    ASSERT_NE(later, nullptr);
    panel_.update_figure(figure);
    EXPECT_NEAR(first_x(*volts), -1.75, 1e-9);
    EXPECT_NEAR(first_x(*later), -1.75, 1e-9);
    EXPECT_DOUBLE_EQ(later->time_shift(), 0.25);

    volts->time_shift(0.0);
    panel_.update_figure(figure);
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Boot));
    panel_.update_figure(figure);
    EXPECT_EQ(view_->manual_offset(), 0.0);
    EXPECT_EQ(volts->time_shift(), 0.0);
    EXPECT_EQ(later->time_shift(), 0.0);
    EXPECT_EQ(volts->x_offset(), at);
    EXPECT_EQ(first_band, band_x());
}

TEST_F(Px4LogFileViewTest, AlignedLogsHaveNoShiftLeft)
{
    const std::string other_path = write_flight_ulog("aligned_flight", 10);
    ASSERT_TRUE(panel_.open_file(other_path)) << panel_.status();
    view_                 = find_px4_file_view(panel_, id_);
    Px4LogFileView* other = find_px4_file_view(panel_, panel_.files().back().id);
    ASSERT_TRUE(view_ && other);
    Figure figure{spectra::FigureConfig{}};
    Axes&  ax = figure.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ASSERT_TRUE(view_->set_comparison(other->file_id(), &figure));
    const auto lines = fields_of(ax);
    ASSERT_EQ(lines.size(), 2u);
    // Each names its file.
    EXPECT_EQ(lines[0]->data_binding(),
              "ulog://battery_status.voltage_v?file=" + spectra::ui::logs::log_source(path_));
    EXPECT_EQ(lines[1]->data_binding(),
              "ulog://battery_status.voltage_v?file=" + spectra::ui::logs::log_source(other_path));

    lines[1]->time_shift(-9.0);
    panel_.update_figure(figure);
    EXPECT_DOUBLE_EQ(other->manual_offset(), 9.0);
    EXPECT_EQ(view_->manual_offset(), 0.0);   // the other log's
    EXPECT_EQ(lines[0]->time_shift(), 0.0);

    ASSERT_TRUE(view_->align_at_arming()) << panel_.status();
    panel_.update_figure(figure);
    EXPECT_EQ(lines[1]->time_shift(), 0.0);
    EXPECT_NEAR(first_x(*lines[0]), first_x(*lines[1]), 1e-9);
    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

// Two logs on one plot: the flight modes of both would lie over each other.
TEST_F(Px4LogFileViewTest, APlotHasTheMarksOfItsFirstLog)
{
    const std::string other_path = write_flight_ulog("second_on_plot", 1);
    ASSERT_TRUE(panel_.open_file(other_path)) << panel_.status();
    const uint32_t  other_id = panel_.files().back().id;
    Px4LogFileView* first    = find_px4_file_view(panel_, id_);
    Px4LogFileView* second   = find_px4_file_view(panel_, other_id);
    ASSERT_TRUE(first && second);
    const auto& fields = panel_.find_file(id_)->reader->fields();
    const auto  volts  = static_cast<size_t>(
        std::ranges::find(fields, "voltage_v", &spectra::logs::LogField::path) - fields.begin());
    Figure figure{spectra::FigureConfig{}};
    Axes&  ax = figure.subplot(1, 1, 1);
    ASSERT_NE(panel_.plot_field(id_, volts, &ax), nullptr);
    panel_.update_figure(figure);
    const size_t bands = band_count(ax);
    ASSERT_NE(panel_.plot_field(other_id, volts, &ax), nullptr);
    panel_.update_figure(figure);
    EXPECT_EQ(fields_of(ax).size(), 2u);
    EXPECT_EQ(band_count(ax), bands);
    EXPECT_TRUE(first->log().decorates(ax));
    EXPECT_FALSE(second->log().decorates(ax));
    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

TEST_F(Px4LogFileViewTest, ALogWithoutArmingCannotBeAligned)
{
    ULogBuilder builder;
    builder.add_format("battery_status:uint64_t timestamp;float voltage_v");
    builder.add_subscription(0, 1, "battery_status");
    const float volts = 12.0f;
    builder.add_data(1, 1000000, reinterpret_cast<const uint8_t*>(&volts), sizeof(volts));
    const std::string other_path = builder.write_to_file(temp_path("never_armed.ulg"));
    ASSERT_TRUE(panel_.open_file(other_path)) << panel_.status();
    view_ = find_px4_file_view(panel_, id_);
    ASSERT_NE(view_, nullptr);

    EXPECT_FALSE(view_->align_at_arming());   // nothing to align with yet
    ASSERT_TRUE(view_->set_comparison(panel_.files().back().id, nullptr));
    EXPECT_FALSE(view_->align_at_arming());
    EXPECT_TRUE(panel_.status_is_error());
    EXPECT_EQ(view_->time_origin(), spectra::px4::TimeOrigin::Boot);

    // Closing the other log ends the comparison.
    panel_.close_file(panel_.files().back().id);
    view_ = find_px4_file_view(panel_, id_);
    ASSERT_NE(view_, nullptr);
    EXPECT_EQ(view_->comparison(), nullptr);
    std::error_code ec;
    std::filesystem::remove(other_path, ec);
}

// ─── The view when a field is added ──────────────────────────────────────

// A field added to a plot the user zoomed leaves the zoom alone.
TEST_F(Px4LogFileViewTest, AFieldKeepsTheViewOfAZoomedPlot)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ax.xlim(1.5, 2.5);
    ax.ylim(11.7, 11.85);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 1.5);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 2.5);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, 11.7);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 11.85);
}

// Only the time was zoomed: the new field is still brought into view in Y.
TEST_F(Px4LogFileViewTest, AFieldFitsYWhenOnlyTheTimeWasZoomed)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ax.xlim(1.5, 2.5);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);   // 5 A
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 1.5);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 2.5);
    EXPECT_LE(ax.y_limits().min, 5.0);
}

// ─── Undo of closing the log ─────────────────────────────────────────────

// The plots belong to the log again: their flight modes have names, a second field brings no
// second set of marks, and the time origin is the one that was chosen.
TEST_F(Px4LogFileViewTest, AReopenedLogHasItsPlotsBack)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));
    view_->update_figure(fig);
    const size_t bands = band_count(ax);
    const size_t lines = event_line_count(ax);
    const double x0    = first_x(*fields_of(ax)[0]);
    ASSERT_GT(bands, 0u);
    ASSERT_EQ(view_->log().mode_bands(ax).size(), bands);

    panel_.close_file(id_);
    ASSERT_TRUE(panel_.reopen_file(id_));
    view_ = find_px4_file_view(panel_, id_);
    ASSERT_NE(view_, nullptr);
    view_->update_figure(fig);

    EXPECT_TRUE(view_->shows(fig));
    EXPECT_EQ(view_->log().mode_bands(ax).size(), bands);
    EXPECT_EQ(view_->time_origin(), spectra::px4::TimeOrigin::Arming);
    EXPECT_DOUBLE_EQ(first_x(*fields_of(ax)[0]), x0);
    EXPECT_EQ(view_->log().csv_columns(fig).size(), 1u);

    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    view_->update_figure(fig);
    EXPECT_EQ(band_count(ax), bands);
    EXPECT_EQ(event_line_count(ax), lines);
}

// The add-on went while the log was closed: the log comes back without its view.
TEST_F(Px4LogFileViewTest, AReopenedLogWithoutTheAddOnIsAPlainLog)
{
    LogBrowserPanel panel;
    const uint64_t  views =
        panel.add_file_view(spectra::px4::make_ulog_file_view_factory(presets_dir_));
    ASSERT_TRUE(panel.open_file(path_)) << panel.status();
    const uint32_t id = panel.files().front().id;
    panel.close_file(id);
    panel.remove_file_view(views);
    ASSERT_TRUE(panel.reopen_file(id));
    EXPECT_EQ(panel.file_view(id), nullptr);
}

// A log of another time next to the first one.
class Px4LogFileViewCompared : public Px4LogFileViewLoading
{
   protected:
    void SetUp() override
    {
        Px4LogFileViewLoading::SetUp();
        panel_.set_background_bytes(std::numeric_limits<uint64_t>::max());
        const std::string name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
        other_path_            = write_flight_ulog(name + "_b", 100);
        ASSERT_TRUE(panel_.open_file(other_path_)) << panel_.status();
        other_id_ = panel_.files().back().id;
        // The list of open files may have moved the views.
        view_  = find_px4_file_view(panel_, id_);
        other_ = find_px4_file_view(panel_, other_id_);
        ASSERT_NE(view_, nullptr);
        ASSERT_NE(other_, nullptr);
    }
    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(other_path_, ec);
        Px4LogFileViewLoading::TearDown();
    }
    // Replace File... in the Data panel.
    spectra::ui::logs::LogReplacement replace_with_other(Figure& figure, spectra::UndoManager& undo)
    {
        panel_.set_figure_access([&figure] { return std::vector<Figure*>{&figure}; },
                                 [](const Figure&) { return true; });
        spectra::px4::Px4UlogBindingProvider provider(
            [&] { return find_px4_file_view(panel_, other_id_)->log().fields(); },
            [&](const spectra::Series& s,
                const std::string&     topic,
                const std::string&     path,
                uint8_t                multi_id)
            {
                for (const uint32_t id : {id_, other_id_})
                    if (Px4LogFileView* v = find_px4_file_view(panel_, id))
                        v->log().filled(s, id == other_id_, topic, path, multi_id);
            },
            [&](const std::string& file) -> spectra::px4::Px4UlogBindingProvider::Log
            {
                const auto* log = panel_.file_named(file);
                if (!log)
                    return {};
                return {find_px4_file_view(panel_, log->id)->log().fields(), log->source};
            });
        using spectra::ui::logs::log_source;
        return spectra::ui::logs::replace_log(&undo,
                                              panel_,
                                              &provider,
                                              log_source(path_),
                                              log_source(other_path_),
                                              false);
    }

    std::string     other_path_;
    uint32_t        other_id_ = 0;
    Px4LogFileView* other_    = nullptr;
};

// Replace File...: the curves, the flight modes and the name of the time axis are those of the
// other flight, and undo brings all of the first one back.
TEST_F(Px4LogFileViewCompared, AnotherLogTakesThePlaceOfOne)
{
    Figure      figure{spectra::FigureConfig{}};
    Axes&       ax    = figure.subplot(1, 1, 1);
    LineSeries* volts = view_->plot_field("battery_status", "voltage_v", 0, &ax);
    ASSERT_NE(volts, nullptr);
    ASSERT_TRUE(view_->set_time_origin(spectra::px4::TimeOrigin::Arming));   // armed at 3 s
    panel_.update_figure(figure);
    ASSERT_NEAR(first_x(*volts), -2.0, 1e-9);
    const std::string label  = ax.xlabel();
    const size_t      bands  = band_count(ax);
    const size_t      events = event_line_count(ax);
    ASSERT_GT(bands, 0u);

    spectra::UndoManager undo;
    const auto           done = replace_with_other(figure, undo);
    panel_.update_figure(figure);
    EXPECT_EQ(done.curves.series, 1u);
    EXPECT_TRUE(done.closed);
    EXPECT_EQ(panel_.files().size(), 1u);
    other_ = find_px4_file_view(panel_, other_id_);
    ASSERT_NE(other_, nullptr);
    EXPECT_EQ(other_->time_origin(), spectra::px4::TimeOrigin::Arming);
    EXPECT_NEAR(first_x(*volts), -2.0, 1e-9) << "counts from the arming of the other flight";
    EXPECT_EQ(ax.xlabel(), label);
    EXPECT_EQ(band_count(ax), bands);
    EXPECT_EQ(event_line_count(ax), events);
    EXPECT_TRUE(other_->log().decorates(ax));

    undo.undo();
    panel_.update_figure(figure);
    ASSERT_EQ(panel_.files().size(), 1u);
    EXPECT_EQ(panel_.files()[0].path, path_);
    EXPECT_NEAR(first_x(*volts), -2.0, 1e-9);
    EXPECT_EQ(band_count(ax), bands);
    EXPECT_EQ(event_line_count(ax), events);
    undo.redo();
    panel_.update_figure(figure);
    EXPECT_EQ(panel_.files()[0].path, other_path_);
    EXPECT_EQ(band_count(ax), bands);
}

// The first log is at 1 to 4 s, the second at 101 to 104 s.
TEST_F(Px4LogFileViewCompared, AFieldOfTheOtherLogKeepsTheTimeOfTheLinkedPlots)
{
    Figure fig;
    Axes&  top    = fig.subplot(3, 1, 1);
    Axes&  bottom = fig.subplot(3, 1, 2);
    bottom.sharex(top);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &top), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &bottom), nullptr);
    const auto before = top.x_limits();
    ASSERT_LT(before.max, 10.0);

    ASSERT_NE(other_->plot_field("battery_status", "voltage_v", 0, &top), nullptr);
    EXPECT_DOUBLE_EQ(top.x_limits().min, before.min);
    EXPECT_DOUBLE_EQ(top.x_limits().max, before.max);
    EXPECT_DOUBLE_EQ(bottom.x_limits().max, before.max);

    // Also in an empty plot linked to them.
    Axes& empty = fig.subplot(3, 1, 3);
    empty.sharex(top);
    ASSERT_NE(other_->plot_field("battery_status", "voltage_v", 0, &empty), nullptr);
    EXPECT_DOUBLE_EQ(top.x_limits().min, before.min);
    EXPECT_DOUBLE_EQ(top.x_limits().max, before.max);
}

// Plots of a flight log that were unlinked stay so: the log's view does not link them again.
TEST_F(Px4LogFileViewTest, UnlinkedPlotsKeepTheirOwnTime)
{
    Figure fig;
    Axes&  top    = fig.subplot(2, 1, 1);
    Axes&  bottom = fig.subplot(2, 1, 2);
    bottom.sharex(top);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &top), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &bottom), nullptr);
    top.xlim(1.0, 4.0);
    panel_.update_figure(fig);
    ASSERT_TRUE(shares_axis(top, spectra::LinkAxis::X));

    EXPECT_EQ(unshare_subplots(fig, spectra::LinkAxis::X), 2u);
    top.xlim(2.0, 3.0);
    panel_.update_figure(fig);
    EXPECT_FALSE(shares_axis(top, spectra::LinkAxis::X));
    EXPECT_DOUBLE_EQ(top.x_limits().max, 3.0);
    EXPECT_DOUBLE_EQ(bottom.x_limits().max, 4.0);
}

TEST_F(Px4LogFileViewCompared, ComparingKeepsTheTimeOnScreen)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    const auto before = ax.x_limits();

    ASSERT_TRUE(view_->set_comparison(other_id_, &fig));
    EXPECT_EQ(fields_of(ax).size(), 4u);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, before.min);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, before.max);

    // Without the other log the plot fits its data by itself again.
    ASSERT_TRUE(view_->set_comparison(0, &fig));
    EXPECT_FALSE(ax.explicit_xlim());
    EXPECT_DOUBLE_EQ(ax.x_limits().max, before.max);
}

// A preset of two logs shows the time of the first, read at once or in the background.
TEST_F(Px4LogFileViewCompared, APresetShowsTheTimeOfTheFirstLog)
{
    ASSERT_TRUE(view_->set_comparison(other_id_, nullptr));
    for (const bool background : {false, true})
    {
        SCOPED_TRACE(background);
        figures_.clear();
        panel_.set_background_bytes(background ? 0 : std::numeric_limits<uint64_t>::max());
        ASSERT_TRUE(view_->apply_preset("Power")) << panel_.status();
        finish(*view_);
        ASSERT_FALSE(figures_.empty());
        size_t compared = 0;
        for (auto& ax : figures_.back()->axes_mut())
        {
            for (LineSeries* s : fields_of(*ax))
                compared += s->label().rfind("B: ", 0) == 0 ? 1 : 0;
            EXPECT_LE(ax->x_limits().min, 1.0);
            EXPECT_GE(ax->x_limits().max, 4.0);
            EXPECT_LT(ax->x_limits().max, 10.0);
        }
        EXPECT_GT(compared, 0u);
    }
}

// The lines of the second log are dashed and have the colour of the line they belong to.
TEST_F(Px4LogFileViewCompared, TheOtherLogIsDashedInTheColourOfItsPair)
{
    const auto pairs_of = [](Figure& fig)
    {
        size_t pairs = 0;
        for (auto& ax : fig.axes_mut())
            for (LineSeries* b : fields_of(*ax))
            {
                if (b->label().rfind("B: ", 0) != 0)
                {
                    EXPECT_EQ(b->line_style(), spectra::LineStyle::Solid) << b->label();
                    continue;
                }
                EXPECT_EQ(b->line_style(), spectra::LineStyle::Dashed) << b->label();
                for (LineSeries* a : fields_of(*ax))
                    if ("B: " + a->label() == b->label())
                    {
                        EXPECT_EQ(a->auto_color_index(), b->auto_color_index()) << b->label();
                        ++pairs;
                    }
            }
        return pairs;
    };
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &ax), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    ASSERT_NE(other_->plot_field("battery_status", "current_a", 0, &ax), nullptr);
    EXPECT_EQ(pairs_of(fig), 1u);

    Figure whole;
    Axes&  both = whole.subplot(1, 1, 1);
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &both), nullptr);
    ASSERT_NE(view_->plot_field("battery_status", "current_a", 0, &both), nullptr);
    ASSERT_TRUE(view_->set_comparison(other_id_, &whole));
    EXPECT_EQ(pairs_of(whole), 2u);

    ASSERT_TRUE(view_->apply_preset("Power")) << panel_.status();
    ASSERT_FALSE(figures_.empty());
    EXPECT_GT(pairs_of(*figures_.back()), 0u);
}

TEST_F(Px4LogFileViewCompared, AReplacedLogStaysForAFieldThatOnlyItHas)
{
    Figure      figure{spectra::FigureConfig{}};
    Axes&       ax    = figure.subplot(1, 1, 1);
    LineSeries* volts = view_->plot_field("battery_status", "voltage_v", 0, &ax);
    LineSeries* gone  = view_->plot_field("battery_status", "current_a", 0, &ax);
    ASSERT_TRUE(volts && gone);
    gone->set_data_binding("ulog://battery_status.gone?file="
                           + spectra::ui::logs::log_source(path_));
    panel_.update_figure(figure);
    spectra::UndoManager undo;
    const auto           done = replace_with_other(figure, undo);
    EXPECT_EQ(done.curves.series, 1u);
    EXPECT_EQ(done.curves.missing, std::vector<std::string>{"battery_status.gone"});
    EXPECT_FALSE(done.closed);
    EXPECT_FALSE(done.computed) << "that curve is a field";
}

TEST_F(Px4LogFileViewCompared, AReplacedLogStaysForItsFormulas)
{
    Figure figure{spectra::FigureConfig{}};
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &figure.subplot(1, 1, 1)),
              nullptr);
    std::string error;
    ASSERT_TRUE(view_->add_formula("", "battery_status.voltage_v * 2", &figure, error)) << error;
    panel_.update_figure(figure);
    spectra::UndoManager undo;
    const auto           done = replace_with_other(figure, undo);
    EXPECT_EQ(done.curves.series, 1u);
    EXPECT_EQ(done.curves.kept, 0u);
    EXPECT_TRUE(done.computed);
    EXPECT_FALSE(done.closed);
}

// ─── Layouts and derived plots ───────────────────────────────────────────

TEST_F(Px4LogFileViewTest, AFigureIsSavedAsAPresetAndDrawnAgain)
{
    Figure figure{spectra::FigureConfig{}};
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &figure.subplot(2, 1, 1)),
              nullptr);
    std::string error;
    ASSERT_TRUE(view_->add_formula("Watts",
                                   "battery_status.voltage_v * battery_status.current_a",
                                   &figure,
                                   error))
        << error;
    const std::string csv = temp_path("px4_formula.csv");
    ASSERT_TRUE(view_->export_csv(figure, csv)) << panel_.status();
    std::ifstream in(csv);
    std::string   header, row;
    std::getline(in, header);
    std::getline(in, row);
    in.close();
    std::filesystem::remove(csv);
    EXPECT_EQ(std::count(header.begin(), header.end(), ','), 2) << header;
    EXPECT_NEAR(std::stod(row.substr(row.rfind(',') + 1)), 11.9 * 5.0, 1e-3) << row;
    ASSERT_FALSE(view_->save_preset("  ", figure));
    ASSERT_TRUE(view_->save_preset("my power", figure)) << panel_.status();

    ASSERT_TRUE(view_->apply_preset("my power")) << panel_.status();
    Figure& drawn = *figures_.back();
    ASSERT_EQ(drawn.axes().size(), 2u);
    EXPECT_EQ(fields_of(*drawn.axes()[0]).front()->label(), "battery_status.voltage_v");
    const auto watts = fields_of(*drawn.axes()[1]);
    ASSERT_EQ(watts.size(), 1u);
    EXPECT_EQ(watts.front()->label(), "Watts");
    EXPECT_NEAR(watts.front()->y_data()[0], 11.9f * 5.0f, 1e-3);

    EXPECT_FALSE(view_->rename_preset("my power", ""));
    ASSERT_TRUE(view_->rename_preset("my power", "energy")) << panel_.status();
    EXPECT_FALSE(view_->apply_preset("my power"));
    EXPECT_TRUE(view_->apply_preset("energy"));
    EXPECT_FALSE(view_->delete_preset("Power"));   // built in
    EXPECT_TRUE(view_->delete_preset("energy"));
    EXPECT_FALSE(view_->apply_preset("energy"));
}

TEST_F(Px4LogFileViewTest, APresetWithAHebrewNameIsSavedListedAndDeleted)
{
    const std::string name = "\xd7\x98\xd7\x99\xd7\xa1\xd7\x94";   // UTF-8, as typed
    Figure            figure{spectra::FigureConfig{}};
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &figure.subplot(1, 1, 1)),
              nullptr);
    ASSERT_TRUE(view_->save_preset(name, figure));
    EXPECT_EQ(spectra::px4::list_preset_files(presets_dir_), std::vector<std::string>{name});
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(presets_dir_)
                                        / u8"\u05d8\u05d9\u05e1\u05d4.json"));
    EXPECT_TRUE(view_->delete_preset(name));
}

TEST_F(Px4LogFileViewTest, ADeletedPresetCanBeRestored)
{
    Figure figure{spectra::FigureConfig{}};
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &figure.subplot(1, 1, 1)),
              nullptr);
    ASSERT_TRUE(view_->save_preset("Mine", figure));
    EXPECT_FALSE(view_->restore_preset());   // nothing deleted
    ASSERT_TRUE(view_->delete_preset("Mine"));
    EXPECT_TRUE(spectra::px4::list_preset_files(presets_dir_).empty());
    ASSERT_TRUE(view_->restore_preset());
    EXPECT_EQ(spectra::px4::list_preset_files(presets_dir_), std::vector<std::string>{"Mine"});
    EXPECT_TRUE(view_->apply_preset("Mine"));

    // A preset saved under the name since then stays.
    ASSERT_TRUE(view_->delete_preset("Mine"));
    ASSERT_TRUE(view_->save_preset("Mine", figure));
    EXPECT_FALSE(view_->restore_preset());
}

TEST_F(Px4LogFileViewTest, ARenameNeverReplacesAnotherPreset)
{
    Figure figure{spectra::FigureConfig{}};
    ASSERT_NE(view_->plot_field("battery_status", "voltage_v", 0, &figure.subplot(1, 1, 1)),
              nullptr);
    ASSERT_TRUE(view_->save_preset("one", figure));
    ASSERT_TRUE(view_->save_preset("two", figure));
    EXPECT_FALSE(view_->rename_preset("one", "two"));
    EXPECT_TRUE(std::filesystem::exists(presets_dir_ + "/one.json"));
    EXPECT_TRUE(std::filesystem::exists(presets_dir_ + "/two.json"));
}

TEST_F(Px4LogFileViewTest, AFormulaThatCannotBeReadSaysWhy)
{
    Figure      figure{spectra::FigureConfig{}};
    std::string error;
    EXPECT_FALSE(view_->add_formula("", "   ", &figure, error));
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_FALSE(view_->add_formula("", "no_topic.x * 2", &figure, error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(figure.axes().empty());   // nothing was added for it
}

// A second log that is chosen while a trajectory is on screen joins it, and leaves with the
// comparison.
TEST(Px4LogFileView, ATrajectoryThatIsThereShowsTheComparedLog)
{
    const auto write = [](const char* name, float north)
    {
        ULogBuilder builder;
        builder.add_format("vehicle_local_position:uint64_t timestamp;float x;float y");
        builder.add_subscription(0, 1, "vehicle_local_position");
        for (uint64_t i = 1; i <= 5; ++i)
        {
            const float p[2] = {north, static_cast<float>(i)};
            builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(p), sizeof(p));
        }
        return builder.write_to_file(temp_path(name));
    };
    const std::string first  = write("way_a.ulg", 1.0f);
    const std::string second = write("way_b.ulg", 7.0f);
    LogBrowserPanel   panel;
    panel.add_file_view(spectra::px4::make_ulog_file_view_factory());
    ASSERT_TRUE(panel.open_file(first) && panel.open_file(second)) << panel.status();
    Px4LogFileView* view = find_px4_file_view(panel, panel.files().front().id);
    ASSERT_NE(view, nullptr);

    Figure figure{spectra::FigureConfig{}};
    ASSERT_TRUE(view->add_trajectory(&figure)) << panel.status();
    Axes& ax = *figure.axes_mut().front();
    ASSERT_EQ(fields_of(ax).size(), 1u);
    const std::string own = fields_of(ax)[0]->label();

    ASSERT_TRUE(view->set_comparison(panel.files().back().id, &figure));
    auto lines = fields_of(ax);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0]->label(), own);
    EXPECT_EQ(lines[1]->label(), "B: " + own);
    EXPECT_FLOAT_EQ(lines[1]->y_data()[0] + static_cast<float>(lines[1]->y_offset()), 7.0f);

    ASSERT_TRUE(view->set_comparison(0, &figure));
    lines = fields_of(ax);
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0]->label(), own);
    std::error_code ec;
    std::filesystem::remove(first, ec);
    std::filesystem::remove(second, ec);
}

TEST(Px4LogFileView, TheTrajectoryIsPlottedOncePerFigure)
{
    ULogBuilder builder;
    builder.add_format("vehicle_local_position:uint64_t timestamp;float x;float y");
    builder.add_subscription(0, 1, "vehicle_local_position");
    for (uint64_t i = 1; i <= 5; ++i)
    {
        const float p[2] = {static_cast<float>(i), 10.0f * static_cast<float>(i)};
        builder.add_data(1, i * 1000000, reinterpret_cast<const uint8_t*>(p), sizeof(p));
    }
    const std::string path = builder.write_to_file(temp_path("trajectory.ulg"));
    LogBrowserPanel   panel;
    panel.add_file_view(spectra::px4::make_ulog_file_view_factory());
    ASSERT_TRUE(panel.open_file(path)) << panel.status();
    Px4LogFileView* view = find_px4_file_view(panel, panel.files().front().id);
    ASSERT_NE(view, nullptr);

    Figure figure{spectra::FigureConfig{}};
    ASSERT_TRUE(view->add_trajectory(&figure)) << panel.status();
    ASSERT_EQ(figure.axes().size(), 1u);
    Axes& ax = *figure.axes_mut().front();
    EXPECT_EQ(ax.xlabel(), "East [m]");
    ASSERT_FALSE(fields_of(ax).empty());
    EXPECT_NEAR(first_x(*fields_of(ax).front()), 10.0, 1e-6);   // east
    ASSERT_TRUE(view->add_trajectory(&figure));
    EXPECT_EQ(figure.axes().size(), 1u);

    // Nor is the time of day of the plot above it.
    Figure plots{spectra::FigureConfig{}};
    Axes&  over_time = plots.subplot(1, 1, 1);
    ASSERT_NE(view->plot_field("vehicle_local_position", "x", 0, &over_time), nullptr);
    over_time.xaxis_datetime(true);
    over_time.xaxis_time_origin(1.7e9);
    ASSERT_TRUE(view->add_trajectory(&plots));
    ASSERT_EQ(plots.axes().size(), 2u);
    EXPECT_FALSE(plots.axes()[1]->xaxis_datetime());

    // A time origin is nothing to a map.
    ASSERT_TRUE(view->set_time_origin(spectra::px4::TimeOrigin::LogStart));
    panel.update_figure(figure);
    EXPECT_NEAR(first_x(*fields_of(ax).front()), 10.0, 1e-6);
    EXPECT_EQ(ax.xlabel(), "East [m]");

    // One metre is as long to the east as to the north.
    ax.set_viewport({0.0f, 0.0f, 400.0f, 200.0f});
    panel.update_figure(figure);
    const auto metres_per_px = [&ax]
    {
        return std::pair{(ax.x_limits().max - ax.x_limits().min) / ax.viewport().w,
                         (ax.y_limits().max - ax.y_limits().min) / ax.viewport().h};
    };
    EXPECT_NEAR(metres_per_px().first, metres_per_px().second, 1e-9);
    ax.auto_fit();
    panel.update_figure(figure);
    EXPECT_NEAR(metres_per_px().first, metres_per_px().second, 1e-9);

    const auto layout = view->layout_of(figure);
    ASSERT_EQ(layout.size(), 1u);
    EXPECT_EQ(layout.front().kind, spectra::px4::SubplotKind::Trajectory);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}
