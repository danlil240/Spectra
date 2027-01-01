// Another log in place of one (Replace File...), and the same fields of several logs in the
// same plots.

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <string>
#include <vector>

#include "computed_curves.hpp"
#include "core/data_binding.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data_sidebar/builtin_providers.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/logs/log_plots.hpp"
#include "ui/workspace/csv_match.hpp"
#include "ulog_builder.hpp"

using namespace spectra;
using namespace spectra::ui;
using namespace spectra::ui::logs;

namespace
{

// A log of a topic "gps" with the fields @p fields, whose values start at @p first.
std::string write_log(const std::string&              name,
                      const std::vector<std::string>& fields,
                      float                           first,
                      double                          start = 1.0)
{
    ULogBuilder b;
    std::string format = "gps:uint64_t timestamp;";
    for (const std::string& f : fields)
        format += "float " + f + ";";
    b.add_format(format);
    b.add_subscription(0, 1, "gps");
    for (size_t i = 0; i < 4; ++i)
    {
        std::vector<float> v(fields.size());
        for (size_t f = 0; f < v.size(); ++f)
            v[f] = first + 10.0f * static_cast<float>(f) + static_cast<float>(i);
        b.add_data(1,
                   static_cast<uint64_t>(1e6 * (start + static_cast<double>(i))),
                   reinterpret_cast<const uint8_t*>(v.data()),
                   v.size() * sizeof(float));
    }
    const auto dir = std::filesystem::temp_directory_path() / "spectra_log_plots";
    std::filesystem::create_directories(dir);
    return b.write_to_file((dir / name).string());
}

// Three logs, of which the last has no "lat", and two plots of the first.
struct Logs : ::testing::Test
{
    std::string     a = write_log("a.ulg", {"alt", "lat"}, 1.0f);
    std::string     b = write_log("b.ulg", {"alt", "lat"}, 100.0f, 5.0);
    std::string     c = write_log("c.ulg", {"alt", "speed"}, 200.0f);
    Figure          figure;
    Axes&           top    = figure.subplot(2, 1, 1);
    Axes&           bottom = figure.subplot(2, 1, 2);
    UndoManager     undo;
    LogBrowserPanel logs;

    Logs()
    {
        logs.set_figure_access([this] { return std::vector<Figure*>{&figure}; },
                               [](const Figure&) { return true; });
        logs.set_edit_recorder(
            [this](const Figure*,
                   const Axes*,
                   const std::string&           label,
                   const std::function<void()>& change)
            {
                Figure* const figures[] = {&figure};
                edit_structure(&undo, figures, label, [&](StructureChange&) { change(); });
            });
    }
    ~Logs() override
    {
        std::error_code ec;
        for (const std::string& path : {a, b, c})
            std::filesystem::remove(path, ec);
    }

    uint32_t open(const std::string& path)
    {
        EXPECT_TRUE(logs.open_file(path)) << logs.status();
        return logs.files().empty() ? 0 : logs.files().back().id;
    }
    uint32_t id_of_file(const std::string& path) const
    {
        const auto* file = logs.file_named(log_source(path));
        return file ? file->id : 0;
    }
    LineSeries* plot(uint32_t file, const char* field, Axes& ax)
    {
        const auto i = logs.find_file(file)->reader->find_field("gps", field);
        return i ? logs.plot_field(file, *i, &ax) : nullptr;
    }
    std::vector<std::string> open_names() const
    {
        std::vector<std::string> out;
        for (const auto& f : logs.files())
            out.push_back(f.name);
        return out;
    }
    LogReplacement replace(const std::string& from, const std::string& to, bool was_open = false)
    {
        return replace_log(&undo, logs, nullptr, log_source(from), log_source(to), was_open);
    }
};

using Names = std::vector<std::string>;

double first_y(const LineSeries* line)
{
    return line->y_offset() + static_cast<double>(line->y_data()[0]);
}

std::vector<double> xs(const Series& s)
{
    const auto&         line = dynamic_cast<const LineSeries&>(s);
    std::vector<double> out;
    for (const float x : line.x_data())
        out.push_back(line.x_offset() + static_cast<double>(x));
    return out;
}

}   // namespace

TEST_F(Logs, EveryCurveShowsTheOtherLogAsOneStep)
{
    const uint32_t old = open(a);
    LineSeries*    alt = plot(old, "alt", top);
    LineSeries*    lat = plot(old, "lat", bottom);
    ASSERT_TRUE(alt && lat);
    alt->label("height");
    open(b);
    const size_t steps = undo.undo_count();

    const LogReplacement done = replace(a, b);
    EXPECT_EQ(done.curves.series, 2u);
    EXPECT_EQ(done.curves.kept, 0u);
    EXPECT_TRUE(done.closed);
    EXPECT_FALSE(done.computed);
    EXPECT_EQ(undo.undo_count(), steps + 1);
    EXPECT_EQ(first_y(alt), 100.0);
    EXPECT_EQ(first_y(lat), 110.0);
    EXPECT_EQ(xs(*alt), (std::vector<double>{5.0, 6.0, 7.0, 8.0}));
    EXPECT_EQ(alt->label(), "height") << "a name of the user's stays";
    EXPECT_EQ(lat->label(), "gps/lat");
    EXPECT_EQ(alt->data_binding(), "ulog://gps.alt?file=" + log_source(b));
    EXPECT_EQ(open_names(), Names{"b.ulg"});

    undo.undo();
    EXPECT_EQ(first_y(alt), 1.0);
    EXPECT_EQ(xs(*alt), (std::vector<double>{1.0, 2.0, 3.0, 4.0}));
    EXPECT_EQ(alt->data_binding(), "ulog://gps.alt?file=" + log_source(a));
    EXPECT_EQ(open_names(), Names{"a.ulg"});
    undo.redo();
    EXPECT_EQ(first_y(lat), 110.0);
    EXPECT_EQ(open_names(), Names{"b.ulg"});
}

TEST_F(Logs, CurvesOfNoFileAreNamed)
{
    ASSERT_TRUE(plot(open(a), "alt", top));
    bottom.line().label("alt - lat");
    open(b);
    EXPECT_EQ(replace(a, b).curves.not_updated, Names{"alt - lat"});
}

TEST_F(Logs, FormulasAreComputedFromTheOtherLog)
{
    const uint32_t old = open(a);
    LineSeries*    alt = plot(old, "alt", top);
    ASSERT_TRUE(alt && plot(old, "lat", bottom));
    Series& twice = test::add_formula(figure, undo, "y * 2", top, *alt);
    Series& error = test::add_formula(figure, undo, "s2_y - s0_y", top, *alt);
    open(b);
    const size_t steps = undo.undo_count();
    EXPECT_EQ(replace(a, b).curves.not_updated, Names{});
    EXPECT_EQ(first_y(&dynamic_cast<LineSeries&>(twice)), 200.0);
    EXPECT_EQ(first_y(&dynamic_cast<LineSeries&>(error)), 10.0);
    EXPECT_EQ(xs(twice), (std::vector<double>{5.0, 6.0, 7.0, 8.0}));
    EXPECT_EQ(xs(error), (std::vector<double>{5.0, 6.0, 7.0, 8.0}));
    EXPECT_EQ(undo.undo_count(), steps + 1);
    undo.undo();
    EXPECT_EQ(first_y(&dynamic_cast<LineSeries&>(twice)), 2.0);
}

TEST_F(Logs, FieldsThatTheOtherLogDoesNotHaveKeepTheirCurves)
{
    const uint32_t old = open(a);
    LineSeries*    alt = plot(old, "alt", top);
    LineSeries*    lat = plot(old, "lat", bottom);
    ASSERT_TRUE(alt && lat);
    open(c);

    const LogReplacement done = replace(a, c);
    EXPECT_EQ(done.curves.series, 1u);
    EXPECT_EQ(done.curves.kept, 1u);
    EXPECT_EQ(done.curves.missing, Names{"gps.lat"});
    EXPECT_EQ(done.curves.failed, "");
    EXPECT_FALSE(done.closed) << "a curve still shows it";
    EXPECT_EQ(first_y(alt), 200.0);
    EXPECT_EQ(first_y(lat), 11.0);
    EXPECT_EQ(lat->data_binding(), "ulog://gps.lat?file=" + log_source(a));
    EXPECT_EQ(open_names(), (Names{"a.ulg", "c.ulg"}));
    undo.undo();
    EXPECT_EQ(first_y(alt), 1.0);
}

TEST(LogMessage, NamesAFewOfTheFields)
{
    EXPECT_EQ(first_names({}), "");
    EXPECT_EQ(first_names({"gps.lat"}), "gps.lat");
    EXPECT_EQ(first_names({"a", "b", "c", "d", "e", "f"}), "a, b, c, d, e, f");
    EXPECT_EQ(first_names({"a", "b", "c", "d", "e", "f", "g", "h"}), "a, b, c, d, e, f and 2 more");
}

TEST_F(Logs, NothingChangesWhenNoCurveFits)
{
    const uint32_t old = open(a);
    LineSeries*    lat = plot(old, "lat", bottom);
    ASSERT_TRUE(lat);
    open(c);
    const size_t         steps = undo.undo_count();
    const LogReplacement done  = replace(a, c);
    EXPECT_EQ(done.curves.series, 0u);
    EXPECT_EQ(done.curves.kept, 1u);
    EXPECT_FALSE(done.closed);
    EXPECT_EQ(undo.undo_count(), steps);
    EXPECT_EQ(first_y(lat), 11.0);
    EXPECT_EQ(open_names(), (Names{"a.ulg", "c.ulg"}));
}

TEST_F(Logs, TheOtherLogDoesNotGetTheTimeShift)
{
    LineSeries* alt = plot(open(a), "alt", top);
    ASSERT_TRUE(alt);
    set_time_shift(&undo, shift_group(logs.figures(), *alt), 1.7);
    open(b);
    EXPECT_EQ(replace(a, b).curves.shift, "+1.70 s");
    EXPECT_EQ(alt->time_shift(), 0.0);
    EXPECT_EQ(xs(*alt)[0], 5.0);
    undo.undo();
    EXPECT_EQ(alt->time_shift(), 1.7);
    EXPECT_NEAR(xs(*alt)[0], 2.7, 1e-9);
}

TEST_F(Logs, FormulasCountFromTheStartOfTheOtherRecording)
{
    constexpr double  MONDAY  = 1.7e9;
    constexpr double  TUESDAY = MONDAY + 86400.0;
    const std::string monday  = write_log("monday.ulg", {"alt"}, 1.0f, MONDAY);
    const std::string tuesday = write_log("tuesday.ulg", {"alt"}, 100.0f, TUESDAY);
    LineSeries*       alt     = plot(open(monday), "alt", top);
    ASSERT_TRUE(alt);
    Series& twice = test::add_formula(figure, undo, "y * 2", top, *alt);
    Series& apart =
        test::add_formula(figure, undo, "y * 3", top, *alt, SeriesTransformMode::NewSubplot);
    const Axes& its_plot = *figure.axes().back();
    ASSERT_EQ(its_plot.xaxis_time_origin(), MONDAY);

    open(tuesday);
    EXPECT_EQ(replace(monday, tuesday).curves.not_updated, Names{});
    const std::vector<double> from_start{0.0, 1.0, 2.0, 3.0};
    EXPECT_EQ(top.xaxis_time_origin(), TUESDAY);
    EXPECT_EQ(its_plot.xaxis_time_origin(), TUESDAY);
    EXPECT_EQ(xs(twice), from_start);
    EXPECT_EQ(xs(apart), from_start);
    for (const std::string& path : {monday, tuesday})
        std::filesystem::remove(path);
}

// Recordings with Unix times are shown from their start: each from its own.
TEST_F(Logs, ARecordingOfAnotherDayCountsFromItsOwnStart)
{
    constexpr double  MONDAY  = 1.7e9;
    constexpr double  TUESDAY = MONDAY + 86400.0;
    const std::string monday  = write_log("monday.ulg", {"alt"}, 1.0f, MONDAY);
    const std::string tuesday = write_log("tuesday.ulg", {"alt"}, 100.0f, TUESDAY);
    LineSeries*       alt     = plot(open(monday), "alt", top);
    ASSERT_TRUE(alt);
    const std::vector<double> from_start{0.0, 1.0, 2.0, 3.0};
    ASSERT_EQ(top.xaxis_time_origin(), MONDAY);
    ASSERT_EQ(xs(*alt), from_start);

    open(tuesday);
    EXPECT_EQ(replace(monday, tuesday).curves.series, 1u);
    EXPECT_EQ(first_y(alt), 100.0);
    EXPECT_EQ(top.xaxis_time_origin(), TUESDAY);
    EXPECT_EQ(xs(*alt), from_start);
    undo.undo();
    EXPECT_EQ(top.xaxis_time_origin(), MONDAY);
    EXPECT_EQ(xs(*alt), from_start);

    // Beside a curve of another log the plot keeps its origin.
    open(tuesday);
    add_log_to_plots(logs, nullptr, figure, id_of_file(tuesday));
    ASSERT_EQ(top.series().size(), 2u);
    EXPECT_EQ(xs(*top.series()[1]), (std::vector<double>{86400.0, 86401.0, 86402.0, 86403.0}));
    for (const std::string& path : {monday, tuesday})
        std::filesystem::remove(path);
}

TEST_F(Logs, ALogThatWasOpenKeepsItsOwnCurvesAndStaysOpenOnUndo)
{
    LineSeries* old   = plot(open(a), "alt", top);
    LineSeries* other = plot(open(b), "alt", bottom);
    ASSERT_TRUE(old && other);
    EXPECT_EQ(replace(a, b, true).curves.series, 1u);
    EXPECT_EQ(first_y(old), 100.0);
    EXPECT_EQ(first_y(other), 100.0);
    EXPECT_EQ(open_names(), Names{"b.ulg"});
    undo.undo();
    EXPECT_EQ(first_y(old), 1.0);
    EXPECT_EQ(open_names(), (Names{"b.ulg", "a.ulg"}));
}

TEST_F(Logs, TransformsAreAppliedToTheOtherLogToo)
{
    LineSeries* alt = plot(open(a), "alt", top);
    ASSERT_TRUE(alt);
    alt->set_data_binding("ulog://gps.alt?steps=Scale%3A2&file=" + log_source(a));
    ASSERT_TRUE(parse_data_binding(alt->data_binding()));
    const std::string steps = parse_data_binding(alt->data_binding())->steps;
    ASSERT_EQ(steps, "Scale:2");
    open(b);
    ASSERT_EQ(replace(a, b).curves.series, 1u);
    EXPECT_FLOAT_EQ(alt->y_offset() + first_y(alt), 200.0);
}

TEST_F(Logs, ACurveWithATransformThatIsNotHereKeepsItsSamples)
{
    LineSeries* alt = plot(open(a), "alt", top);
    ASSERT_TRUE(alt);
    auto binding  = *parse_data_binding(alt->data_binding());
    binding.steps = "NoSuchTransform";
    alt->set_data_binding(format_data_binding(binding));
    open(b);
    const LogReplacement done = replace(a, b);
    EXPECT_EQ(done.curves.kept, 1u);
    EXPECT_NE(done.curves.failed.find("NoSuchTransform"), std::string::npos) << done.curves.failed;
    ASSERT_EQ(alt->point_count(), 4u);
    EXPECT_EQ(first_y(alt), 1.0);
}

TEST_F(Logs, ALogIsAddedToThePlotsOfAnother)
{
    const uint32_t first = open(a);
    LineSeries*    alt   = plot(first, "alt", top);
    LineSeries*    lat   = plot(first, "lat", bottom);
    ASSERT_TRUE(alt && lat);
    const uint32_t second = open(b);
    const uint32_t third  = open(c);
    EXPECT_EQ(fields_to_add(logs, nullptr, figure, first).size(), 0u);
    ASSERT_EQ(fields_to_add(logs, nullptr, figure, second).size(), 2u);
    ASSERT_EQ(fields_to_add(logs, nullptr, figure, third).size(), 1u);
    const size_t steps = undo.undo_count();

    EXPECT_EQ(add_log_to_plots(logs, nullptr, figure, second), 2u);
    EXPECT_EQ(undo.undo_count(), steps + 1);
    ASSERT_EQ(top.series().size(), 2u);
    ASSERT_EQ(bottom.series().size(), 2u);
    const Series& alt2 = *top.series()[1];
    const Series& lat2 = *bottom.series()[1];
    EXPECT_EQ(alt->label(), "gps/alt (a)");
    EXPECT_EQ(alt2.label(), "gps/alt (b)");
    EXPECT_EQ(lat2.label(), "gps/lat (b)");
    EXPECT_EQ(alt2.auto_color_index(), lat2.auto_color_index()) << "one colour per log";
    EXPECT_NE(alt2.auto_color_index(), alt->auto_color_index());
    EXPECT_NE(alt2.auto_color_index(), lat->auto_color_index());

    // Again: all of it is there.  The third has one of the two.
    EXPECT_EQ(add_log_to_plots(logs, nullptr, figure, second), 0u);
    EXPECT_EQ(add_log_to_plots(logs, nullptr, figure, third), 1u);
    ASSERT_EQ(top.series().size(), 3u);
    EXPECT_EQ(bottom.series().size(), 2u);
    EXPECT_EQ(top.series()[2]->label(), "gps/alt (c)");
    EXPECT_NE(top.series()[2]->auto_color_index(), alt2.auto_color_index());

    // "Hide b.ulg in all plots".
    const auto of_b = csv_curves_of_file(figure, *top.series()[1]);
    EXPECT_EQ(of_b.size(), 2u);
    undo.undo();
    undo.undo();
    EXPECT_EQ(top.series().size(), 1u);
    EXPECT_EQ(top.series()[0]->label(), "gps/alt");
}

TEST_F(Logs, StatesAreAddedAndReplacedToo)
{
    LineSeries* const alt = plot(open(a), "alt", top);
    ASSERT_NE(alt, nullptr);
    StateSeries& strip = bottom.states();
    const auto   of_a  = parse_data_binding(alt->data_binding());
    ASSERT_TRUE(of_a);
    ASSERT_EQ(read_log_field(logs, *of_a, bottom, strip).status, BindingStatus::Bound);
    strip.label("gps/alt");
    strip.set_data_binding(alt->data_binding());
    ASSERT_EQ(strip.state_names(), (Names{"1", "2", "3", "4"}));
    Figure* const figures[] = {&figure};
    set_time_shift(&undo, shift_group(figures, *alt), 2.5);
    EXPECT_EQ(strip.time_shift(), 2.5);

    const uint32_t second = open(b);
    ASSERT_EQ(add_log_to_plots(logs, nullptr, figure, second), 2u);
    ASSERT_EQ(bottom.series().size(), 2u);
    const auto* other = dynamic_cast<const StateSeries*>(bottom.series()[1].get());
    ASSERT_NE(other, nullptr);
    EXPECT_EQ(other->label(), "gps/alt (b)");
    EXPECT_EQ(other->name_at(0), "100");
    EXPECT_EQ(other->time_shift(), 0.0);
    undo.undo();
    EXPECT_EQ(bottom.series().size(), 1u);

    const auto done = replace(a, b, true);
    EXPECT_EQ(done.curves.series, 2u);
    EXPECT_EQ(strip.name_at(0), "100");
    EXPECT_EQ(strip.time_shift(), 0.0);
    undo.undo();
    EXPECT_EQ(strip.name_at(0), "1");
    EXPECT_EQ(strip.time_shift(), 2.5);
}

TEST_F(Logs, SeveralCurvesInAPlotKeepTheirColoursPerField)
{
    const uint32_t first = open(a);
    LineSeries*    alt   = plot(first, "alt", top);
    LineSeries*    lat   = plot(first, "lat", top);
    ASSERT_TRUE(alt && lat);
    ASSERT_EQ(add_log_to_plots(logs, nullptr, figure, open(b)), 2u);
    ASSERT_EQ(top.series().size(), 4u);
    EXPECT_EQ(top.series()[2]->auto_color_index(), alt->auto_color_index());
    EXPECT_EQ(top.series()[3]->auto_color_index(), lat->auto_color_index());
    EXPECT_EQ(top.series()[2]->line_style(), LineStyle::Dashed);
    // Of the third there is one curve only: it looks like no other log all the same.
    ASSERT_EQ(add_log_to_plots(logs, nullptr, figure, open(c)), 1u);
    EXPECT_EQ(top.series()[4]->auto_color_index(), alt->auto_color_index());
    EXPECT_EQ(top.series()[4]->line_style(), LineStyle::Dotted);
}

TEST_F(Logs, TheSameFieldOfEveryOpenLog)
{
    const uint32_t first = open(a);
    open(b);
    open(c);
    const auto field = [&](const char* name)
    { return *logs.find_file(first)->reader->find_field("gps", name); };
    EXPECT_EQ(field_of_all(logs, first, field("alt")).size(), 3u);
    EXPECT_EQ(field_of_all(logs, first, field("lat")).size(), 2u);
    EXPECT_TRUE(field_of_all(logs, 99, 0).empty());
}

// The menu of a log in the Data panel.
TEST_F(Logs, TheDataPanelOffersItPerLogAndPerField)
{
    using data_sidebar::DataSidebarModel;
    using data_sidebar::RowKind;
    const uint32_t           first  = open(a);
    const uint32_t           second = open(b);
    std::vector<std::string> asked;
    DataSidebarModel         model;
    auto                     files = std::make_unique<data_sidebar::LogFileProvider>(&logs, [] {});
    auto&                    provider = *files;
    EXPECT_FALSE(provider.supports_replace());
    EXPECT_FALSE(provider.supports_add_to_plots());
    provider.set_plot_hooks([&](const std::string& path) { asked.push_back(path); },
                            [this] { return &figure; },
                            {});
    model.add_provider(std::move(files));
    ASSERT_TRUE(provider.supports_replace());
    provider.replace_source(first);
    EXPECT_EQ(asked, Names{a});

    EXPECT_FALSE(provider.can_add_to_plots(second)) << "nothing is plotted";
    ASSERT_TRUE(plot(first, "alt", top));
    EXPECT_FALSE(provider.can_add_to_plots(first));
    ASSERT_TRUE(provider.can_add_to_plots(second));
    EXPECT_EQ(provider.add_to_plots(second), "Added 1 curve of b.ulg");
    EXPECT_FALSE(provider.can_add_to_plots(second)) << "it is there";

    // One field of every log, in one plot.
    model.set_placer([this](DataSidebarModel::PlotPlace, const DataSidebarModel::PlotFn& draw)
                     { return draw(data_sidebar::PlotTarget{.axes = &bottom}); });
    model.refresh();
    model.set_query("lat");
    const auto row = std::ranges::find(model.rows(), RowKind::Field, &data_sidebar::DataRow::kind);
    ASSERT_NE(row, model.rows().end());
    const auto done = model.plot_same_fields(static_cast<size_t>(row - model.rows().begin()),
                                             DataSidebarModel::PlotPlace::NewSubplot);
    EXPECT_TRUE(done.ok) << done.message;
    ASSERT_EQ(bottom.series().size(), 2u);
    EXPECT_EQ(bottom.series()[0]->label(), "gps/lat (a)");
    EXPECT_EQ(bottom.series()[1]->label(), "gps/lat (b)");
}

// The logs given with a layout take the place of those that it names.
TEST(LogMatch, SamePathThenSameNameThenInOrder)
{
    const auto match = [](const Names& bindings, const Names& files)
    {
        Names out;
        for (const CsvMatch& m : match_log_files(bindings, files))
            out.push_back(m.source + " <- " + m.file);
        std::ranges::sort(out);
        return out;
    };
    const Names two = {"ulog://gps.alt?file=/d/one.ulg",
                       "ulog://gps.lat?file=/d/one.ulg",
                       "ulog://gps.alt?file=/d/two.ulg"};
    EXPECT_EQ(match(two, {"/n/x.ulg"}), (Names{"/d/one.ulg <- /n/x.ulg"}));
    EXPECT_EQ(match(two, {"/n/x.ulg", "/n/y.ulg"}),
              (Names{"/d/one.ulg <- /n/x.ulg", "/d/two.ulg <- /n/y.ulg"}));
    EXPECT_EQ(match(two, {"/n/two.ulg", "/n/y.ulg"}),
              (Names{"/d/one.ulg <- /n/y.ulg", "/d/two.ulg <- /n/two.ulg"}));
    // A layout of one log names none.
    EXPECT_EQ(match({"ulog://gps.alt"}, {"/n/x.ulg"}), (Names{" <- /n/x.ulg"}));
    // A ULog is no recording, and a CSV file neither.
    EXPECT_TRUE(match(two, {"/n/x.mcap"}).empty());
    EXPECT_TRUE(match({"log:///imu.x"}, {"/n/x.ulg"}).empty());
    EXPECT_TRUE(match({"csv:///d/run.csv#a"}, {"/n/x.ulg"}).empty());
}
