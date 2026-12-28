// A field of a log over another one instead of over time.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "core/data_binding.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/time_shift.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/xy_plot.hpp"
#include "ui/data_sidebar/builtin_providers.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/logs/log_plots.hpp"
#include "ui/overlay/visibility_refit.hpp"
#include "ulog_builder.hpp"

using namespace spectra;
using namespace spectra::ui;
using namespace spectra::ui::logs;
using namespace spectra::ui::data_sidebar;

namespace
{

template <typename... T>
std::vector<uint8_t> packed(T... values)
{
    std::vector<uint8_t> out;
    const auto           put = [&](auto v)
    {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + sizeof(v));
    };
    (put(values), ...);
    return out;
}

// "pos" (x, y, z) once a second from 1 to 5 s, x = `first` + 10 k and y = k * k; "bat" (v) every
// half second from 0.5 to 6 s, v = its time; "mode" (m, word) at 1 and 3.2 s.
std::string write_flight(const std::string& name, float first = 0.0f)
{
    ULogBuilder b;
    b.add_format("pos:uint64_t timestamp;float x;float y;float z;");
    b.add_format("bat:uint64_t timestamp;float v;");
    b.add_format("mode:uint64_t timestamp;uint8_t m;char[4] word;");
    b.add_format("late:uint64_t timestamp;float v;");
    b.add_subscription(0, 1, "pos");
    b.add_subscription(0, 2, "bat");
    b.add_subscription(0, 3, "mode");
    b.add_subscription(0, 4, "late");
    const auto add = [&](uint16_t id, double t, const std::vector<uint8_t>& row)
    { b.add_data(id, static_cast<uint64_t>(t * 1e6), row.data(), row.size()); };
    for (int k = 0; k < 5; ++k)
    {
        const auto f = static_cast<float>(k);
        add(1, 1.0 + k, packed(first + 10.0f * f, f * f, -f));
    }
    for (int k = 1; k <= 12; ++k)
        add(2, 0.5 * k, packed(0.5f * static_cast<float>(k)));
    add(3, 1.0, packed(uint8_t{2}, 'R', 'U', 'N', '\0'));
    add(3, 3.2, packed(uint8_t{4}, 'O', 'F', 'F', '\0'));
    add(4, 100.0, packed(1.0f));
    add(4, 101.0, packed(2.0f));
    const auto dir = std::filesystem::temp_directory_path() / "spectra_log_xy";
    std::filesystem::create_directories(dir);
    return b.write_to_file((dir / name).string());
}

std::vector<double> xs(const LineSeries& line)
{
    std::vector<double> out;
    for (size_t i = 0; i < line.point_count(); ++i)
        out.push_back(line.x_offset() + line.x_at(i));
    return out;
}

std::vector<double> ys(const LineSeries& line)
{
    std::vector<double> out;
    for (size_t i = 0; i < line.point_count(); ++i)
        out.push_back(line.y_offset() + line.y_at(i));
    return out;
}

using Values = std::vector<double>;

struct LogXy : ::testing::Test
{
    std::string     a = write_flight("a.ulg");
    Figure          figure;
    Axes&           ax = figure.subplot(1, 1, 1);
    UndoManager     undo;
    LogBrowserPanel logs;
    uint32_t        id = 0;

    LogXy()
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
        EXPECT_TRUE(logs.open_file(a)) << logs.status();
        id = logs.files().back().id;
    }
    ~LogXy() override
    {
        std::error_code ec;
        std::filesystem::remove(a, ec);
    }
    size_t field(const char* topic, const char* path) const
    {
        const auto i = logs.find_file(id)->reader->find_field(topic, path);
        EXPECT_TRUE(i) << topic << "." << path;
        return i.value_or(0);
    }
    LineSeries* plot(size_t x, size_t y, Axes* on = nullptr)
    {
        return logs.plot_xy(id, x, y, on ? on : &ax);
    }
    LineSeries* track() { return plot(field("pos", "x"), field("pos", "y")); }
};

}   // namespace

TEST_F(LogXy, FieldsOfATopicArePairedSampleBySample)
{
    const LineSeries* line = track();
    ASSERT_NE(line, nullptr) << logs.status();
    EXPECT_EQ(xs(*line), (Values{0, 10, 20, 30, 40}));
    EXPECT_EQ(ys(*line), (Values{0, 1, 4, 9, 16}));
    EXPECT_EQ(line->label(), "pos/y vs x");
    EXPECT_EQ(line->data_binding(), "ulog://pos.y?x=pos.x&file=" + log_source(a));
    EXPECT_EQ(ax.xlabel(), "pos/x");
    EXPECT_EQ(ax.ylabel(), "pos/y");
    EXPECT_FALSE(logs.status_is_error());
    EXPECT_NE(logs.status().find("pos/y vs x"), std::string::npos) << logs.status();
}

// "bat" runs from 0.5 to 6 s at another rate, "pos" from 1 to 5 s.
TEST_F(LogXy, TheXOfAnotherTopicIsInterpolatedAtTheTimesOfY)
{
    const LineSeries* line = plot(field("bat", "v"), field("pos", "y"));
    ASSERT_NE(line, nullptr) << logs.status();
    EXPECT_EQ(xs(*line), (Values{1, 2, 3, 4, 5}));
    EXPECT_EQ(line->label(), "pos/y vs bat/v");

    // No sample of y before the first or after the last x.
    const LineSeries* other = plot(field("pos", "x"), field("bat", "v"));
    ASSERT_NE(other, nullptr) << logs.status();
    EXPECT_EQ(xs(*other), (Values{0, 5, 10, 15, 20, 25, 30, 35, 40}));
    EXPECT_EQ(ys(*other).front(), 1.0);
    EXPECT_EQ(ys(*other).back(), 5.0);
}

// Nothing is between the modes 2 and 4.
TEST_F(LogXy, AWholeNumberOnXKeepsTheValueLoggedLast)
{
    const LineSeries* line = plot(field("mode", "m"), field("bat", "v"));
    ASSERT_NE(line, nullptr) << logs.status();
    EXPECT_EQ(ys(*line), (Values{1, 1.5, 2, 2.5, 3, 3.5, 4, 4.5, 5, 5.5, 6}));
    EXPECT_EQ(xs(*line), (Values{2, 2, 2, 2, 2, 4, 4, 4, 4, 4, 4}));
}

TEST_F(LogXy, WhatCannotBePairedSaysWhy)
{
    EXPECT_EQ(plot(field("mode", "word"), field("pos", "y")), nullptr);
    EXPECT_TRUE(logs.status_is_error());
    EXPECT_NE(logs.status().find("mode/word"), std::string::npos) << logs.status();
    EXPECT_EQ(plot(field("pos", "y"), field("mode", "word")), nullptr);
    EXPECT_EQ(plot(field("late", "v"), field("pos", "y")), nullptr);
    EXPECT_NE(logs.status().find("same time"), std::string::npos) << logs.status();
    EXPECT_EQ(plot(9999, 0), nullptr);
    EXPECT_TRUE(ax.series().empty());
    EXPECT_EQ(ax.xlabel(), "");
}

TEST_F(LogXy, AFieldOverTimeDoesNotGoOnItsPlot)
{
    ASSERT_NE(track(), nullptr);
    EXPECT_EQ(logs.plot_signal(id, field("bat", "v"), &ax), nullptr);
    EXPECT_TRUE(logs.status_is_error());
    EXPECT_NE(logs.status().find("new subplot"), std::string::npos) << logs.status();
    EXPECT_EQ(ax.series().size(), 1u);

    Axes& below = figure.subplot(2, 1, 2);
    ASSERT_NE(logs.plot_signal(id, field("bat", "v"), &below), nullptr);
    EXPECT_EQ(plot(field("pos", "x"), field("pos", "y"), &below), nullptr);
    EXPECT_NE(logs.status().find("new subplot"), std::string::npos) << logs.status();
    EXPECT_EQ(below.series().size(), 1u);
}

// Undo leaves no name of a field on the x of what is plotted next.
TEST_F(LogXy, UndoTakesTheAxisNamesAwayToo)
{
    logs.edit(nullptr, &ax, "Plot", [&] { track(); });
    ASSERT_EQ(ax.series().size(), 1u);
    ASSERT_TRUE(undo.undo());
    EXPECT_TRUE(ax.series().empty());
    EXPECT_EQ(ax.xlabel(), "");
    EXPECT_EQ(ax.ylabel(), "");
}

TEST_F(LogXy, ALayoutReadsItAgain)
{
    const LineSeries* line = track();
    ASSERT_NE(line, nullptr);
    LineSeries& again   = figure.subplot(2, 1, 2).line();
    const auto  binding = parse_data_binding(line->data_binding());
    ASSERT_TRUE(binding);
    EXPECT_EQ(read_log_field(logs, *binding, ax, again).status, BindingStatus::Bound);
    EXPECT_EQ(xs(again), xs(*line));
    EXPECT_EQ(ys(again), ys(*line));

    DataBinding gone = *binding;
    gone.x_field     = "nothing";
    const auto read  = read_log_field(logs, gone, ax, again);
    EXPECT_EQ(read.status, BindingStatus::Unresolved);
    EXPECT_TRUE(read.no_field);
    EXPECT_NE(read.message.find("nothing"), std::string::npos) << read.message;
}

// Its x is no time: moving the log along the time leaves it where it is.
TEST_F(LogXy, ATimeShiftOfTheLogDoesNotMoveIt)
{
    LineSeries* line = track();
    ASSERT_NE(line, nullptr);
    Axes&       below = figure.subplot(2, 1, 2);
    LineSeries* over_time =
        dynamic_cast<LineSeries*>(logs.plot_signal(id, field("bat", "v"), &below));
    ASSERT_NE(over_time, nullptr) << logs.status();
    Figure* const    figures[] = {&figure};
    const ShiftGroup group     = shift_group_of_file(figures, a);
    ASSERT_EQ(group.curves.size(), 1u);
    EXPECT_EQ(group.curves[0].series, over_time);
    ASSERT_TRUE(set_time_shift(&undo, group, 7.0));
    EXPECT_EQ(line->time_shift(), 0.0);
    const LineSeries* later = track();
    ASSERT_NE(later, nullptr);
    EXPECT_EQ(later->time_shift(), 0.0);
}

// 1.8e9, a longitude in 1e-7 degrees, is the size of a Unix time too.
TEST_F(LogXy, AnotherLogInItsPlace)
{
    LineSeries* line = track();
    ASSERT_NE(line, nullptr);
    const std::string b = write_flight("b.ulg", 1.8e9f);
    ASSERT_TRUE(logs.open_file(b));
    const auto done = replace_log(&undo, logs, nullptr, log_source(a), log_source(b), false);
    EXPECT_EQ(done.curves.series, 1u);
    EXPECT_EQ(done.curves.kept, 0u);
    EXPECT_NEAR(xs(*line).front(), 1.8e9, 200.0);
    EXPECT_EQ(line->data_binding(), "ulog://pos.y?x=pos.x&file=" + log_source(b));
    EXPECT_EQ(line->label(), "pos/y vs x");
    std::filesystem::remove(b);
}

TEST_F(LogXy, AnotherLogBesideIt)
{
    ASSERT_NE(track(), nullptr);
    const std::string b = write_flight("b.ulg", 5.0f);
    ASSERT_TRUE(logs.open_file(b));
    EXPECT_EQ(add_log_to_plots(logs, nullptr, figure, logs.files().back().id), 1u);
    ASSERT_EQ(ax.series().size(), 2u);
    EXPECT_EQ(xs(dynamic_cast<const LineSeries&>(*ax.series()[1])), (Values{5, 15, 25, 35, 45}));
    EXPECT_EQ(ax.series()[1]->label(), "pos/y vs x (b)");
    std::filesystem::remove(b);
}

// A track is no longer than it was flown: a metre is as long up as it is to the right.
TEST_F(LogXy, ATrackIsDrawnToScale)
{
    ASSERT_NE(track(), nullptr);
    ax.set_viewport({0.0f, 0.0f, 400.0f, 400.0f});
    logs.update_figure(figure);
    const auto per_pixel = [&]
    {
        const auto x = ax.x_limits();
        const auto y = ax.y_limits();
        return std::pair{(x.max - x.min) / ax.viewport().w, (y.max - y.min) / ax.viewport().h};
    };
    EXPECT_NEAR(per_pixel().first, per_pixel().second, 1e-9);
    EXPECT_LE(ax.x_limits().min, 0.0);
    EXPECT_GE(ax.x_limits().max, 40.0);
    EXPECT_FALSE(view_differs_from_fit(ax)) << "all of it is in view";

    // Also in a window of another shape, and with a curve more.
    ax.set_viewport({0.0f, 0.0f, 900.0f, 300.0f});
    logs.update_figure(figure);
    EXPECT_NEAR(per_pixel().first, per_pixel().second, 1e-9);
    ASSERT_NE(plot(field("pos", "x"), field("pos", "z")), nullptr);
    logs.update_figure(figure);
    EXPECT_NEAR(per_pixel().first, per_pixel().second, 1e-9);
    EXPECT_LE(ax.y_limits().min, -4.0);

    // What the user zoomed to stays.
    ax.xlim(2.0, 3.0);
    ax.ylim(0.0, 9.0);
    logs.update_figure(figure);
    EXPECT_EQ(ax.x_limits().min, 2.0);
    EXPECT_EQ(ax.y_limits().max, 9.0);
}

// Hiding the longer of two tracks fits the other one, to scale as well.
TEST_F(LogXy, ATrackStaysToScaleWhenAnotherIsHidden)
{
    ASSERT_NE(track(), nullptr);
    LineSeries* lower = plot(field("pos", "x"), field("pos", "z"));
    ASSERT_NE(lower, nullptr);
    ax.set_viewport({0.0f, 0.0f, 400.0f, 400.0f});
    logs.update_figure(figure);
    change_visibility_refit(&ax, [&] { ax.series_mut()[0]->visible(false); });
    logs.update_figure(figure);
    EXPECT_FALSE(view_differs_from_fit(ax));
    EXPECT_NEAR(ax.x_limits().max - ax.x_limits().min, ax.y_limits().max - ax.y_limits().min, 1e-9);
    EXPECT_NEAR(0.5 * (ax.y_limits().min + ax.y_limits().max), -2.0, 1e-6);
}

TEST_F(LogXy, OtherFieldsFillThePlot)
{
    ASSERT_NE(plot(field("bat", "v"), field("pos", "y")), nullptr);
    ax.set_viewport({0.0f, 0.0f, 400.0f, 400.0f});
    const AxisLimits x = ax.x_limits();
    const AxisLimits y = ax.y_limits();
    logs.update_figure(figure);
    EXPECT_EQ(ax.x_limits().min, x.min);
    EXPECT_EQ(ax.x_limits().max, x.max);
    EXPECT_EQ(ax.y_limits().max, y.max);
}

TEST(XyPlot, WhichFieldsHaveOneUnit)
{
    const auto one_unit = [](const char* x_source, const char* x, const char* source, const char* y)
    {
        DataBinding b;
        b.scheme   = BindingScheme::Log;
        b.source   = source;
        b.field    = y;
        b.x_source = x_source;
        b.x_field  = x;
        return has_one_unit(b);
    };
    EXPECT_TRUE(one_unit("pos", "x", "pos", "y"));
    EXPECT_TRUE(one_unit("/odom", "pose.position.y", "/odom", "pose.position.x"));
    EXPECT_TRUE(one_unit("pos", "vx", "pos", "vy"));
    EXPECT_TRUE(one_unit("pos", "position[1]", "pos", "position[0]"));
    EXPECT_FALSE(one_unit("pos", "x", "vel", "y"));
    EXPECT_FALSE(one_unit("pos", "x", "pos", "vy"));
    EXPECT_FALSE(one_unit("gps", "lon", "gps", "lat"));
    EXPECT_FALSE(one_unit("out", "output[0]", "out", "current[1]"));
    EXPECT_FALSE(one_unit("", "", "pos", "x"));
}

// ─── From the Data sidebar ───────────────────────────────────────────────────

namespace
{

struct SidebarXy : LogXy
{
    DataSidebarModel model;
    int              subplots = 0;

    SidebarXy()
    {
        BuiltinProviderHooks hooks;
        hooks.log_panel = &logs;
        install_builtin_providers(model, hooks);
        model.set_target_provider(
            [this]
            {
                PlotTarget t;
                t.axes = &ax;
                return t;
            });
        model.set_placer(
            [this](DataSidebarModel::PlotPlace place, const DataSidebarModel::PlotFn& plot)
            {
                EXPECT_EQ(place, DataSidebarModel::PlotPlace::NewSubplot);
                ++subplots;
                PlotTarget t;
                t.axes = &figure.subplot(2, 1, 2);
                return plot(t);
            });
        model.refresh();
        model.set_query("a.ulg");   // all fields are shown
    }
    size_t row(const std::string& group, const std::string& name) const
    {
        for (size_t i = 0; i < model.rows().size(); ++i)
        {
            const DataRow& r = model.rows()[i];
            if (r.kind != RowKind::Field)
                continue;
            const DataField& f = model.sources(r.provider)[r.source].fields[r.field];
            if (f.group == group && f.name == name)
                return i;
        }
        ADD_FAILURE() << "no row " << group << "/" << name;
        return 0;
    }
};

}   // namespace

// As in PlotJuggler: x is the one that was selected first, wherever it is in the list.
TEST_F(SidebarXy, TheFieldSelectedFirstIsX)
{
    model.select(row("pos", "y"));
    EXPECT_FALSE(model.selected_xy()) << "one field";
    model.toggle_field(row("pos", "x"));
    auto xy = model.selected_xy();
    ASSERT_TRUE(xy);
    EXPECT_EQ(model.xy_text(*xy), "x vs y");

    model.select(row("pos", "x"));
    model.extend_selection_to(row("pos", "y"));
    xy = model.selected_xy();
    ASSERT_TRUE(xy);
    EXPECT_EQ(model.xy_text(*xy), "y vs x");
    std::swap(xy->x, xy->y);
    EXPECT_EQ(model.xy_text(*xy), "x vs y");

    model.toggle_field(row("pos", "z"));
    EXPECT_FALSE(model.selected_xy()) << "three fields";
}

TEST_F(SidebarXy, FieldsOfTwoTopicsAreNamedWithThem)
{
    model.select(row("pos", "x"));
    model.toggle_field(row("bat", "v"));
    const auto xy = model.selected_xy();
    ASSERT_TRUE(xy);
    EXPECT_EQ(model.xy_text(*xy), "bat/v vs pos/x");
}

TEST_F(SidebarXy, WordsAreNoXy)
{
    model.select(row("pos", "x"));
    model.toggle_field(row("mode", "word"));
    EXPECT_FALSE(model.selected_xy());
}

TEST_F(SidebarXy, ItIsPlottedWhereNoCurveIsOverTime)
{
    model.select(row("pos", "x"));
    model.toggle_field(row("pos", "y"));
    const auto xy = model.selected_xy();
    ASSERT_TRUE(xy);
    EXPECT_TRUE(model.plot_xy(*xy, model.current_target()).ok) << model.status();
    EXPECT_TRUE(model.plot_xy(*xy, model.current_target()).ok);
    EXPECT_EQ(subplots, 0);
    EXPECT_EQ(ax.series().size(), 2u);
    EXPECT_FALSE(model.status_is_error());
    // It is no curve of the field over time, which the rows are marked with.
    EXPECT_EQ(model.plotted_count(model.fields_of(model.selected_fields())), 0u);
}

TEST_F(SidebarXy, BesideCurvesOverTimeItGetsANewSubplot)
{
    ASSERT_NE(logs.plot_signal(id, field("bat", "v"), &ax), nullptr);
    model.select(row("pos", "x"));
    model.toggle_field(row("pos", "y"));
    const auto xy = model.selected_xy();
    ASSERT_TRUE(xy);
    EXPECT_TRUE(model.plot_xy(*xy, model.current_target()).ok) << model.status();
    EXPECT_EQ(subplots, 1);
    EXPECT_EQ(ax.series().size(), 1u);
    ASSERT_EQ(figure.axes().size(), 2u);
    EXPECT_EQ(figure.axes()[1]->series().size(), 1u);
}
