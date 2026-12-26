// Marked ranges of the x axis (events): on the axes, in files and pictures, and the
// operations of the Events window on them.

#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "draw/axes_frame.hpp"
#include "draw/marked_ranges.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/overlay/marked_events.hpp"
#include "ui/workspace/document_tracker.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;
using namespace spectra::events;

namespace
{

MarkedRange range(double start, double end, const std::string& name = "")
{
    MarkedRange r;
    r.start = start;
    r.end   = end;
    r.name  = name;
    return r;
}

// Two plots over seconds from 0 to 100, one of them with a right Y axis.
struct TwoPlots
{
    TwoPlots() : top(figure.subplot(2, 1, 1)), bottom(figure.subplot(2, 1, 2))
    {
        for (Axes* ax : {&top, &bottom})
        {
            ax->line(std::vector<float>{0.0f, 100.0f}, std::vector<float>{0.0f, 1.0f});
            ax->xlim(0.0, 100.0);
            ax->ylim(0.0, 1.0);
        }
        bottom.xlabel("Time (s)");
        top.set_viewport({100.0f, 0.0f, 200.0f, 100.0f});
        bottom.set_viewport({100.0f, 120.0f, 200.0f, 100.0f});
    }

    Figure      figure;
    Axes&       top;
    Axes&       bottom;
    UndoManager undo;
};

std::vector<MarkedBand> bands_of(const Axes& axes, float char_width = 6.0f)
{
    return marked_bands(
        axes,
        axes_data_map(axes),
        Color{0.0f, 0.0f, 1.0f, 1.0f},
        {[char_width](const std::string& t) { return char_width * static_cast<float>(t.size()); },
         10.0f});
}

}   // namespace

// ─── On the axes ────────────────────────────────────────────────────────────

TEST(MarkedRanges, ARangeWithoutPlaceIsDroppedAndAReversedOneIsTurned)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    axes.marked_ranges({range(5.0, 2.0, "back"),
                        range(std::nan(""), 2.0, "none"),
                        range(0.0, std::numeric_limits<double>::infinity(), "endless")});
    ASSERT_EQ(axes.marked_ranges().size(), 1u);
    EXPECT_EQ(axes.marked_ranges()[0].start, 2.0);
    EXPECT_EQ(axes.marked_ranges()[0].end, 5.0);
    EXPECT_EQ(axes.marked_ranges()[0].duration(), 3.0);
}

TEST(MarkedRanges, AChangeOfThemIsAChangeOfTheDocument)
{
    TwoPlots   p;
    const auto before = figure_fingerprint(p.figure);
    p.top.marked_ranges({range(1.0, 2.0, "a")});
    const auto marked = figure_fingerprint(p.figure);
    EXPECT_NE(marked, before);
    p.top.marked_ranges({range(1.0, 2.0, "b")});
    EXPECT_NE(figure_fingerprint(p.figure), marked);
    p.top.marked_ranges({});
    EXPECT_EQ(figure_fingerprint(p.figure), before);
}

// ─── In files ───────────────────────────────────────────────────────────────

namespace
{

MarkedRange detailed()
{
    MarkedRange r = range(1.8e9 + 0.125, 1.8e9 + 7.25, "Motor \"3\" {failed}");
    r.note        = "first line\nsecond";
    r.color       = Color{0.25f, 0.5f, 0.75f, 1.0f};
    r.id          = 7;
    return r;
}

void expect_same(const MarkedRange& a, const MarkedRange& b)
{
    EXPECT_EQ(a.start, b.start);
    EXPECT_EQ(a.end, b.end);
    EXPECT_EQ(a.name, b.name);
    EXPECT_EQ(a.note, b.note);
    EXPECT_EQ(a.id, b.id);
    ASSERT_EQ(a.color.has_value(), b.color.has_value());
    if (a.color)
    {
        EXPECT_EQ(a.color->r, b.color->r);
        EXPECT_EQ(a.color->b, b.color->b);
    }
}

}   // namespace

TEST(MarkedRanges, ASavedFigureBringsThemBack)
{
    TwoPlots p;
    p.bottom.marked_ranges({detailed(), range(3.0, 3.0)});
    std::stringstream file;
    ASSERT_TRUE(FigureSerializer::save(file, p.figure));
    Figure back;
    ASSERT_TRUE(FigureSerializer::load(file, back));
    EXPECT_TRUE(back.axes()[0]->marked_ranges().empty());
    const auto& ranges = back.axes()[1]->marked_ranges();
    ASSERT_EQ(ranges.size(), 2u);
    expect_same(ranges[0], detailed());
    expect_same(ranges[1], range(3.0, 3.0));
}

TEST(MarkedRanges, ALayoutBringsThemAlong)
{
    TwoPlots p;
    p.bottom.marked_ranges({detailed(), range(3.0, 3.0)});
    WorkspaceData data = Workspace::capture({&p.figure}, 0, "dark", false, 0.0f, false);
    Workspace::make_layout(data);
    WorkspaceData back;
    ASSERT_TRUE(Workspace::deserialize_json(Workspace::serialize_json(data), back));
    ASSERT_EQ(back.figures.size(), 1u);
    const auto           fig = Workspace::build_layout_figure(back.figures[0]);
    std::vector<Figure*> figures{fig.get()};
    ASSERT_TRUE(Workspace::apply(back, figures));
    EXPECT_TRUE(fig->axes()[0]->marked_ranges().empty());
    ASSERT_EQ(fig->axes()[1]->marked_ranges().size(), 2u);
    expect_same(fig->axes()[1]->marked_ranges()[0], detailed());
    expect_same(fig->axes()[1]->marked_ranges()[1], range(3.0, 3.0));
}

TEST(MarkedRanges, ALayoutFromBeforeThemKeepsThoseOfTheFigure)
{
    TwoPlots      p;
    WorkspaceData data = Workspace::capture({&p.figure}, 0, "dark", false, 0.0f, false);
    std::string   text = Workspace::serialize_json(data);
    const auto    at   = text.find("\"marked_ranges\"");
    ASSERT_NE(at, std::string::npos);
    text.replace(at, std::string("\"marked_ranges\"").size(), "\"something_else\"");
    WorkspaceData old;
    ASSERT_TRUE(Workspace::deserialize_json(text, old));
    p.top.marked_ranges({range(1.0, 2.0, "kept")});
    std::vector<Figure*> figures{&p.figure};
    ASSERT_TRUE(Workspace::apply(old, figures));
    EXPECT_EQ(p.top.marked_ranges().size(), 1u);
}

// ─── With the data ──────────────────────────────────────────────────────────

TEST(MarkedRanges, StayOnTheirSamplesWhenTheAxisShowsDates)
{
    Figure figure;
    Axes&  axes = figure.subplot(1, 1, 1);
    auto&  line = axes.line(std::vector<float>{0.0f, 10.0f}, std::vector<float>{0.0f, 1.0f});
    line.x_offset(1.8e9);
    axes.xaxis_datetime(true);
    axes.marked_ranges({range(1.8e9 + 2.0, 1.8e9 + 4.0)});
    set_x_axis_datetime(axes, false);
    EXPECT_NEAR(axes.marked_ranges()[0].start - line.x_offset(), 2.0, 1e-6);
    set_x_axis_datetime(axes, true);
    EXPECT_NEAR(axes.marked_ranges()[0].start, 1.8e9 + 2.0, 1e-6);
    EXPECT_NEAR(axes.marked_ranges()[0].end, 1.8e9 + 4.0, 1e-6);
}

TEST(MarkedRanges, ANewSubplotShowsThoseOfItsNeighbour)
{
    TwoPlots p;
    keep_event(&p.undo, p.figure, p.bottom, range(1.0, 2.0, "a"), nullptr);
    Axes* const added = add_subplot(p.figure, &p.bottom, false);
    ASSERT_NE(added, nullptr);
    ASSERT_EQ(added->marked_ranges().size(), 1u);
    EXPECT_EQ(marked_events(p.figure).size(), 1u);
}

// ─── Drawn ──────────────────────────────────────────────────────────────────

TEST(MarkedBands, AreCutOffAtThePlot)
{
    TwoPlots p;
    p.top.marked_ranges(
        {range(-50.0, 10.0), range(40.0, 60.0), range(90.0, 500.0), range(200, 300)});
    const auto bands = bands_of(p.top);
    ASSERT_EQ(bands.size(), 3u);
    EXPECT_FLOAT_EQ(bands[0].x0, 100.0f);
    EXPECT_FLOAT_EQ(bands[0].x1, 120.0f);
    EXPECT_FALSE(bands[0].starts);
    EXPECT_TRUE(bands[0].ends);
    EXPECT_FLOAT_EQ(bands[1].x0, 180.0f);
    EXPECT_FLOAT_EQ(bands[1].x1, 220.0f);
    EXPECT_TRUE(bands[2].starts);
    EXPECT_FALSE(bands[2].ends);
}

TEST(MarkedBands, ALogAxisStartsARangeFromZeroAtItsEdge)
{
    TwoPlots p;
    p.top.xscale(ScaleType::Log10);
    p.top.xlim(1.0, 100.0);
    p.top.marked_ranges({range(0.0, 10.0), range(-5.0, -1.0)});
    const auto bands = bands_of(p.top);
    ASSERT_EQ(bands.size(), 1u);
    EXPECT_FLOAT_EQ(bands[0].x0, 100.0f);
    EXPECT_FALSE(bands[0].starts);
    EXPECT_FLOAT_EQ(bands[0].x1, 200.0f);
}

TEST(MarkedBands, NamesDoNotCoverEachOther)
{
    TwoPlots p;
    p.top.marked_ranges(
        {range(40.0, 60.0, "abc"), range(42.0, 62.0, "def"), range(5, 6, "beside")});
    const auto bands = bands_of(p.top);
    ASSERT_EQ(bands.size(), 3u);
    EXPECT_EQ(bands[0].name.text, "abc");
    EXPECT_EQ(bands[1].name.text, "def");
    EXPECT_GT(bands[1].name.y, bands[0].name.y + 9.0f);
    // It does not fit in a band of two pixels.
    EXPECT_GT(bands[2].name.x, bands[2].x1);
    EXPECT_EQ(bands[2].name.y, bands[0].name.y);
}

TEST(MarkedBands, NamesStayInThePlot)
{
    TwoPlots                 p;
    std::vector<MarkedRange> many;
    for (int i = 0; i < 40; ++i)
        many.push_back(range(98.0, 99.0, std::string(200, 'x')));
    p.top.marked_ranges(many);
    const auto bands = bands_of(p.top);
    ASSERT_EQ(bands.size(), 40u);
    std::size_t named = 0;
    for (const MarkedBand& band : bands)
    {
        if (band.name.text.empty())
            continue;
        ++named;
        EXPECT_GE(band.name.x, 100.0f);
        EXPECT_LE(band.name.x + 6.0f * static_cast<float>(band.name.text.size()), 300.0f);
        EXPECT_LT(band.name.y, 60.0f);
    }
    EXPECT_GE(named, 1u);
    EXPECT_LT(named, 8u);
}

TEST(MarkedBands, AVectorPictureHasBandAndName)
{
    TwoPlots   p;
    const auto plain = SvgExporter::to_string(p.figure);
    EXPECT_EQ(plain.find("marked-range"), std::string::npos);
    p.top.marked_ranges({range(40.0, 60.0, "Take-off")});
    const auto svg  = SvgExporter::to_string(p.figure);
    const auto band = svg.find("marked-ranges");
    const auto name = svg.find(">Take-off<");
    ASSERT_NE(band, std::string::npos);
    ASSERT_NE(name, std::string::npos);
    // The band is behind the grid and the data, the name above.
    const auto grid = svg.find("\"grid");
    if (grid != std::string::npos)
    {
        EXPECT_LT(band, grid);
    }
    const auto data = svg.find("class=\"series\"");
    ASSERT_NE(data, std::string::npos);
    EXPECT_LT(band, data);
    EXPECT_GT(name, data);
}

// ─── Operations ─────────────────────────────────────────────────────────────

TEST(MarkedEvents, KeepingOneShowsItInEveryPlotOverTheSameX)
{
    TwoPlots p;
    p.top.xlabel("Time (s)");
    Axes& other = p.figure.subplot(4, 1, 3);
    other.xlabel("Frequency (Hz)");
    other.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    // The x of a histogram are values.
    Axes& values = p.figure.subplot(4, 1, 4);
    values.histogram(std::vector<float>{0.0f, 1.0f, 1.0f}, 4);
    const EventKey key = keep_event(&p.undo, p.figure, p.top, range(1.0, 2.0, "a"), nullptr);
    EXPECT_EQ(p.top.marked_ranges().size(), 1u);
    EXPECT_EQ(p.bottom.marked_ranges().size(), 1u);
    EXPECT_TRUE(other.marked_ranges().empty());
    EXPECT_TRUE(values.marked_ranges().empty());
    const auto events = marked_events(p.figure);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].key, key);
    EXPECT_EQ(events[0].places.size(), 2u);

    EXPECT_EQ(p.undo.undo_count(), 1u);
    ASSERT_TRUE(p.undo.undo());
    EXPECT_TRUE(marked_events(p.figure).empty());
    ASSERT_TRUE(p.undo.redo());
    EXPECT_EQ(marked_events(p.figure).size(), 1u);
}

TEST(MarkedEvents, AreListedByStartAndNamedApart)
{
    TwoPlots p;
    EXPECT_EQ(unused_name(p.figure), "Event 1");
    const auto a = keep_event(nullptr, p.figure, p.top, range(5.0, 6.0, "Event 2"), nullptr);
    const auto b = keep_event(nullptr, p.figure, p.top, range(1.0, 2.0, "Event 3"), nullptr);
    EXPECT_NE(a.id, b.id);
    const auto events = marked_events(p.figure);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].range().name, "Event 3");
    EXPECT_EQ(unused_name(p.figure), "Event 4");
}

TEST(MarkedEvents, AChangeGoesToAllPlotsAsOneStep)
{
    TwoPlots       p;
    const EventKey key = keep_event(nullptr, p.figure, p.top, range(1.0, 2.0, "a"), nullptr);
    change_event(&p.undo,
                 p.figure,
                 *find_event(p.figure, key),
                 "Rename",
                 [](MarkedRange& r) { r.name = "b"; });
    EXPECT_EQ(p.top.marked_ranges()[0].name, "b");
    EXPECT_EQ(p.bottom.marked_ranges()[0].name, "b");
    ASSERT_TRUE(p.undo.undo());
    EXPECT_EQ(p.top.marked_ranges()[0].name, "a");
    EXPECT_EQ(p.bottom.marked_ranges()[0].name, "a");
    EXPECT_FALSE(p.undo.can_undo());

    remove_event(&p.undo, p.figure, *find_event(p.figure, key));
    EXPECT_TRUE(marked_events(p.figure).empty());
    ASSERT_TRUE(p.undo.undo());
    EXPECT_EQ(p.bottom.marked_ranges().size(), 1u);
}

TEST(MarkedEvents, WithoutAnIdEachIsAnEventOfItsOwn)
{
    TwoPlots p;
    p.top.marked_ranges({range(1.0, 2.0, "a"), range(1.0, 2.0, "a")});
    p.bottom.marked_ranges({range(1.0, 2.0, "a")});
    const auto events = marked_events(p.figure);
    ASSERT_EQ(events.size(), 3u);
    remove_event(nullptr, p.figure, events[1]);
    EXPECT_EQ(p.top.marked_ranges().size(), 1u);
    EXPECT_EQ(p.bottom.marked_ranges().size(), 1u);
}

TEST(MarkedEvents, AreFoundUnderTheMouse)
{
    TwoPlots p;
    keep_event(nullptr, p.figure, p.top, range(10.0, 20.0, "a"), nullptr);
    keep_event(nullptr, p.figure, p.top, range(15.0, 40.0, "b"), nullptr);
    EXPECT_EQ(events_at(p.figure, p.top, 125.0, 0.0).size(), 1u);
    EXPECT_EQ(events_at(p.figure, p.top, 135.0, 0.0).size(), 2u);
    EXPECT_EQ(events_at(p.figure, p.top, 182.0, 4.0).size(), 1u);
    EXPECT_TRUE(events_at(p.figure, p.top, 200.0, 4.0).empty());
}

TEST(MarkedEvents, AreShownWithoutChangingTheZoom)
{
    TwoPlots p;
    p.top.xlim(0.0, 10.0);
    EXPECT_FALSE(view_with(p.top, 2.0, 3.0).has_value());
    const auto short_one = view_with(p.top, 50.0, 52.0);
    ASSERT_TRUE(short_one.has_value());
    EXPECT_DOUBLE_EQ(short_one->min, 46.0);
    EXPECT_DOUBLE_EQ(short_one->max, 56.0);
    // Longer than the view: from its start.
    const auto long_one = view_with(p.top, 50.0, 90.0);
    ASSERT_TRUE(long_one.has_value());
    EXPECT_DOUBLE_EQ(long_one->min, 49.0);
    EXPECT_DOUBLE_EQ(long_one->max, 59.0);
    // Already there.
    p.top.xlim(long_one->min, long_one->max);
    EXPECT_FALSE(view_with(p.top, 50.0, 90.0).has_value());

    p.top.xscale(ScaleType::Log10);
    p.top.xlim(1.0, 10.0);
    const auto decade = view_with(p.top, 1000.0, 1000.0);
    ASSERT_TRUE(decade.has_value());
    EXPECT_NEAR(decade->max / decade->min, 10.0, 1e-9);
}

// ─── Dragging an end ────────────────────────────────────────────────────────

TEST(EdgeDragging, MovesTheEndInEveryPlotAsOneStep)
{
    TwoPlots p;
    keep_event(nullptr, p.figure, p.top, range(10.0, 20.0, "a"), nullptr);
    EdgeDrag drag;
    EXPECT_FALSE(drag.press(p.figure, p.top, 130.0, 4.0));   // between the two
    ASSERT_TRUE(drag.press(p.figure, p.top, 141.0, 4.0));    // 1 px right of the end
    drag.move(p.figure, 161.0);
    EXPECT_NEAR(p.top.marked_ranges()[0].end, 30.0, 1e-6);
    EXPECT_NEAR(p.bottom.marked_ranges()[0].end, 30.0, 1e-6);
    drag.move(p.figure, 181.0);
    drag.release(&p.undo, p.figure);
    EXPECT_FALSE(drag.active());
    EXPECT_EQ(p.undo.undo_count(), 1u);
    EXPECT_NEAR(p.bottom.marked_ranges()[0].end, 40.0, 1e-6);
    ASSERT_TRUE(p.undo.undo());
    EXPECT_EQ(p.top.marked_ranges()[0].end, 20.0);
    EXPECT_EQ(p.bottom.marked_ranges()[0].end, 20.0);
}

TEST(EdgeDragging, PastTheOtherEndTurnsTheRange)
{
    TwoPlots p;
    keep_event(nullptr, p.figure, p.top, range(10.0, 20.0, "a"), nullptr);
    EdgeDrag drag;
    ASSERT_TRUE(drag.press(p.figure, p.top, 120.0, 4.0));
    drag.move(p.figure, 180.0);
    EXPECT_NEAR(p.top.marked_ranges()[0].start, 20.0, 1e-6);
    EXPECT_NEAR(p.top.marked_ranges()[0].end, 40.0, 1e-6);
    drag.move(p.figure, 0.0);   // not out of the plot
    EXPECT_NEAR(p.top.marked_ranges()[0].start, 0.0, 1e-6);
    drag.cancel(p.figure);
    EXPECT_EQ(p.top.marked_ranges()[0].start, 10.0);
    EXPECT_EQ(p.top.marked_ranges()[0].end, 20.0);
}

TEST(EdgeDragging, AClickOnAnEndChangesNothing)
{
    TwoPlots p;
    keep_event(nullptr, p.figure, p.top, range(10.0, 20.0, "a"), nullptr);
    EdgeDrag drag;
    ASSERT_TRUE(drag.press(p.figure, p.top, 122.0, 4.0));
    drag.move(p.figure, 122.0);
    drag.release(&p.undo, p.figure);
    EXPECT_EQ(p.top.marked_ranges()[0].start, 10.0);
    EXPECT_FALSE(p.undo.can_undo());
}

TEST(EdgeDragging, AnotherFigureOrARemovedEventIsLeftAlone)
{
    TwoPlots p, q;
    keep_event(nullptr, p.figure, p.top, range(10.0, 20.0, "a"), nullptr);
    keep_event(nullptr, q.figure, q.top, range(10.0, 20.0, "a"), nullptr);
    EdgeDrag drag;
    ASSERT_TRUE(drag.press(p.figure, p.top, 120.0, 4.0));
    drag.move(p.figure, 130.0);
    drag.release(&q.undo, q.figure);
    EXPECT_EQ(q.top.marked_ranges()[0].start, 10.0);
    EXPECT_FALSE(q.undo.can_undo());

    ASSERT_TRUE(drag.press(p.figure, p.top, 130.0, 4.0));
    p.top.marked_ranges({});
    p.bottom.marked_ranges({});
    drag.move(p.figure, 150.0);
    drag.release(&p.undo, p.figure);
    EXPECT_FALSE(p.undo.can_undo());
}
