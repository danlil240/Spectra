// The backend's figures reach the windows as documents (protocol 1.2): every
// change a request makes to the FigureModel must leave a window's figure,
// built from the documents and samples the model sends, equal to the figure
// the old snapshot builds from the model's state.

#include <gtest/gtest.h>

#include <algorithm>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_stats.hpp>

#include "agent/snapshot_figure_builder.hpp"
#include "daemon/figure_model.hpp"
#include "doc/doc_state.hpp"
#include "ipc/axes_format_state.hpp"
#include "ipc/figure_document.hpp"
#include "ui/app/figure_snapshot.hpp"

using namespace spectra;

namespace
{

// A window's copy of one figure, fed the messages the model sends.  Like
// spectra-window it also keeps the messages in a cache, from which it builds
// the figure again when another figure of the window gets a whole document.
struct Window
{
    std::unique_ptr<Figure> figure;
    std::vector<uint8_t>    doc;
    ipc::FigureDocument     cache;
    ipc::DocumentReceiver   receiver;
    int                     full = 0, properties = 0, samples = 0, rebuilds = 0;
    size_t                  sample_bytes = 0;

    void feed(const std::vector<ipc::Message>& messages)
    {
        for (const auto& m : messages)
        {
            auto event = receiver.receive(m);
            if (!event)
                continue;
            using Kind = ipc::DocumentReceiver::Event::Kind;
            switch (event->kind)
            {
                case Kind::Full:
                    figure = ipc::build_figure(event->document);
                    ASSERT_TRUE(figure);
                    doc   = event->document.doc;
                    cache = event->document;
                    ++full;
                    break;
                case Kind::Properties:
                    ASSERT_TRUE(figure);
                    cache.doc = event->document.doc;
                    // Like spectra-window: what does not apply in place is
                    // built again from the cache.
                    if (!ipc::update_figure(*figure, doc, event->document.doc))
                        rebuild();
                    doc = event->document.doc;
                    ++properties;
                    break;
                case Kind::Samples:
                    ASSERT_TRUE(figure);
                    sample_bytes += event->samples.data.size();
                    cache.store(event->samples);
                    if (!ipc::apply_figure_samples(*figure, event->samples))
                        rebuild();
                    ++samples;
                    break;
            }
        }
    }

    void rebuild()
    {
        figure = ipc::build_figure(cache);
        ASSERT_TRUE(figure);
        ++rebuilds;
    }
};

// The figure the old window built from the model's snapshot.
std::unique_ptr<Figure> from_snapshot(daemon::FigureModel& model, uint64_t id)
{
    auto snap = model.snapshot({id});
    EXPECT_EQ(snap.figures.size(), 1u);
    return agent::build_figure_from_snapshot(snap.figures.at(0));
}

// Document and samples of @p f, for comparing two figures.
std::pair<std::vector<uint8_t>, std::vector<std::vector<uint8_t>>> state_of(const Figure& f)
{
    auto d = ipc::capture_figure_document(f, 1);
    EXPECT_TRUE(d);
    std::vector<std::vector<uint8_t>> s;
    for (auto& x : d->samples)
        s.push_back(std::move(x.data));
    return {std::move(d->doc), std::move(s)};
}

// Which properties of two FigureDoc buffers differ (figure and axes).
std::string explain(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    const auto x = doc::decode<doc::fb::FigureDocT>(a);
    const auto y = doc::decode<doc::fb::FigureDocT>(b);
    if (!x || !y)
        return "a document does not decode";
    std::string out;
    if (x->figure && y->figure)
        out +=
            "figure: " + doc::prop_names<doc::fb::FigureStateT>(doc::diff(*x->figure, *y->figure));
    if (x->axes.size() != y->axes.size())
        return out + "; axes count";
    for (size_t i = 0; i < x->axes.size(); ++i)
    {
        const auto* p = x->axes[i]->axes.AsAxesState();
        const auto* q = y->axes[i]->axes.AsAxesState();
        if (p && q)
            out += "; axes " + std::to_string(i) + ": "
                   + doc::prop_names<doc::fb::AxesStateT>(doc::diff(*p, *q));
    }
    if (x->series.size() != y->series.size())
        out += "; series count";
    return out;
}

// A figure with every kind of axes and series the old snapshot carries,
// loaded into the model as an app's STATE_SNAPSHOT would be.
uint64_t load_rich_figure(daemon::FigureModel& model)
{
    Figure                   fig;
    const std::vector<float> x{0.f, 1.f, 2.f, 3.f, 4.f};
    const std::vector<float> y{1.f, 3.f, 2.f, 5.f, 4.f};
    const std::vector<float> z{0.f, 1.f, 0.f, 1.f, 0.f};

    auto& a = fig.subplot(2, 2, 1);
    a.line(x, y).label("line");
    a.scatter(x, z).label("scatter");
    a.bar(x, y);
    a.title("first");
    a.text(1.f, 2.f, "note");
    auto& tw = a.twinx();
    tw.line(x, z).label("on twin");

    auto& b = fig.subplot3d(2, 2, 2);
    b.line3d(x, y, z);
    b.scatter3d(x, z, y);

    auto&                    c = fig.subplot(2, 2, 3);
    const std::vector<float> values{1.f, 2.f, 2.f, 3.f, 7.f, 4.f, 5.f, 6.f};
    c.box_plot().add_box(1.f, values);
    c.histogram(values, 4);
    c.line(y, x).label("late line");

    ipc::StateSnapshotPayload snap;
    snap.figures.push_back(figure_to_snapshot(fig, 0));
    const auto ids = model.load_snapshot(snap);
    EXPECT_EQ(ids.size(), 1u);
    return ids.at(0);
}

struct DaemonDocuments : ::testing::Test
{
    daemon::FigureModel model;
    uint64_t            id = 0;
    Window              window;
    int                 allowed_rebuilds = 0;   // for the next step only

    void SetUp() override
    {
        id              = load_rich_figure(model);
        const auto docs = model.documents({id});
        ASSERT_EQ(docs.size(), 1u);
        window.feed(ipc::document_messages(docs[0], 1, 1, 1));
        ASSERT_TRUE(window.figure);
        expect_same("the first document");
    }

    // Publishes @p ops the way publish_to_windows() does.
    ipc::StateDiffPayload publish(std::vector<ipc::DiffOp> ops)
    {
        ipc::StateDiffPayload diff, rest;
        diff.ops = std::move(ops);
        for (auto& u : model.window_updates(diff, 1, rest, [](uint64_t) { return true; }))
        {
            EXPECT_EQ(u.figure_id, id);
            window.feed(u.messages);
        }
        return rest;
    }

    void expect_same(const char* what)
    {
        auto expected = from_snapshot(model, id);
        ASSERT_TRUE(expected) << what;
        const auto want = state_of(*expected);
        const auto got  = state_of(*window.figure);
        EXPECT_TRUE(want.first == got.first)
            << what << ": the documents differ (" << explain(want.first, got.first) << ")";
        EXPECT_EQ(want.second.size(), got.second.size()) << what;
        EXPECT_TRUE(want.second == got.second) << what << ": the samples differ";

        auto rebuilt = ipc::build_figure(window.cache);
        ASSERT_TRUE(rebuilt) << what << ": the window's cache does not build";
        const auto again = state_of(*rebuilt);
        EXPECT_TRUE(want.first == again.first) << what << ": the cache's document differs ("
                                               << explain(want.first, again.first) << ")";
        EXPECT_TRUE(want.second == again.second) << what << ": the cache's samples differ";

        // The window took the change in place: spectra-window rebuilds every
        // figure it shows from the cache otherwise (losing their pan and zoom).
        EXPECT_EQ(window.rebuilds, allowed_rebuilds) << what << ": the window had to rebuild";
        window.rebuilds  = 0;
        allowed_rebuilds = 0;
    }

    void step(const char* what, std::vector<ipc::DiffOp> ops)
    {
        publish(std::move(ops));
        expect_same(what);
    }

    // The first series of @p type in the model's figure-wide list.
    uint32_t index_of_type(const std::string& type)
    {
        const auto  snap   = model.snapshot({id});
        const auto& series = snap.figures.at(0).series;
        for (uint32_t i = 0; i < series.size(); ++i)
            if (series[i].type == type)
                return i;
        ADD_FAILURE() << "no series of type " << type;
        return 0;
    }

    // A series' index in the model's figure-wide list.
    uint32_t index_of(const std::string& name)
    {
        const auto  snap   = model.snapshot({id});
        const auto& series = snap.figures.at(0).series;
        for (uint32_t i = 0; i < series.size(); ++i)
            if (series[i].name == name)
                return i;
        std::string names;
        for (const auto& s : series)
            names += " '" + s.name + "'";
        ADD_FAILURE() << "no series " << name << " among" << names;
        return 0;
    }
};

}   // namespace

TEST_F(DaemonDocuments, PropertyChangesSendOnlyProperties)
{
    const uint32_t LINE = index_of("line"), SCATTER = index_of("scatter"),
                   TWIN_LINE = index_of("on twin"), BAR = LINE + 2;
    const int full = window.full;
    step("axis limits", {model.set_axis_limits(id, 0, -1, 9, -2, 8)});
    step("3D limits", {model.set_axis_zlimits(id, 1, -3, 3)});
    step("grid", {model.set_grid_visible(id, 0, false)});
    step("colorbar", {model.set_colorbar_visible(id, 2, true)});
    step("colorbar label", {model.set_colorbar_label(id, 2, "units")});
    step("x label", {model.set_axis_xlabel(id, 0, "time")});
    step("y label", {model.set_axis_ylabel(id, 2, "value")});
    step("axes title", {model.set_axis_title(id, 1, "space")});
    step("figure title", {model.set_figure_title(id, "renamed")});
    step("suptitle", {model.set_figure_suptitle(id, "over all")});
    step("layout", {model.set_figure_layout(id, false, ShareAxes::None, ShareAxes::None)});
    step("colour", {model.set_series_color(id, LINE, 0.2f, 0.4f, 0.6f, 1.f)});
    step("colour letter", {model.set_series_color_letter(id, SCATTER, 'r')});
    step("palette slot", {model.set_series_palette_index(id, TWIN_LINE, 3)});
    step("visible", {model.set_series_visible(id, SCATTER, false)});
    step("width", {model.set_line_width(id, LINE, 4.f)});
    step("marker size", {model.set_marker_size(id, SCATTER, 9.f)});
    step("line style", {model.set_series_line_style(id, LINE, 2)});
    step("marker style", {model.set_series_marker_style(id, SCATTER, 3)});
    step("opacity", {model.set_opacity(id, BAR, 0.5f)});
    step("label", {model.set_series_label(id, TWIN_LINE, "right")});

    ipc::DiffOp op;
    ASSERT_TRUE(model.set_axis_format(id, 0, 1, 0, -1, -1, &op));
    step("log scale", {op});
    ASSERT_TRUE(model.set_axis_ticks(id, 0, 0, true, {0, 2, 4}, {"a", "b", "c"}, &op));
    step("ticks", {op});

    EXPECT_EQ(window.full, full) << "a property change resent the document";
    EXPECT_EQ(window.samples, 0) << "a property change resent samples";
}

TEST_F(DaemonDocuments, AnnotationsChangeInPlace)
{
    ipc::SnapshotAnnotationState a;
    a.x    = 2.f;
    a.y    = 3.f;
    a.text = "added";
    ipc::DiffOp op;
    ASSERT_TRUE(model.add_annotation(id, 2, a, &op));
    step("add", {op});
    a.text = "edited";
    ASSERT_TRUE(model.set_annotation(id, 0, 0, a, &op));
    step("set", {op});
    ASSERT_TRUE(model.clear_annotations(id, 2, &op));
    step("clear", {op});
    EXPECT_EQ(window.samples, 0);
}

TEST_F(DaemonDocuments, DataReplacesOneSeries)
{
    const uint32_t LINE = index_of("line"), SCATTER = index_of("scatter"),
                   TWIN_LINE = index_of("on twin");
    step("line data", {model.set_series_data(id, LINE, {0.f, 0.f, 1.f, 1.f, 2.f, 4.f})});
    EXPECT_EQ(window.samples, 1);
    step("twin data", {model.set_series_data(id, TWIN_LINE, {5.f, 5.f, 6.f, 7.f})});
    step("origin", {model.set_series_origin(id, LINE, 100.0, -50.0)});
    step("append", {model.append_series_data(id, SCATTER, {9.f, 9.f, 10.f, 8.f})});
    step("rolling append", {model.append_series_data(id, LINE, {3.f, 3.f, 4.f, 2.f}, 3)});
}

TEST_F(DaemonDocuments, StructureChangesResendTheDocument)
{
    const uint32_t SCATTER = index_of("scatter");
    uint32_t       added   = 0;
    // Added to the first axes, after every other series in the model's list:
    // its place in the document is in the middle.
    step("add series", {model.add_series_with_diff(id, "added", "line", 0, added)});
    step("its data", {model.set_series_data(id, added, {1.f, 1.f, 2.f, 3.f})});
    step("its colour", {model.set_series_color(id, added, 1.f, 0.f, 0.f, 1.f)});
    step("remove a middle series", {model.remove_series(id, SCATTER)});
    // The added series moved down one in the model's list.
    step("added, after the removal", {model.set_line_width(id, added - 1, 5.f)});

    ipc::DiffOp op;
    ASSERT_TRUE(model.set_figure_style(id, "minimal", &op));
    step("style", {op});
}

// The backend builds its figure again for these, but the axes and series stay:
// the windows get properties and the changed series, not every sample again.
TEST_F(DaemonDocuments, StyleAndStatsDataSendOnlyWhatChanged)
{
    const int   full    = window.full;
    const int   samples = window.samples;
    ipc::DiffOp op;
    ASSERT_TRUE(model.set_figure_style(id, "minimal", &op));
    step("style", {op});
    EXPECT_EQ(window.full, full);
    EXPECT_EQ(window.samples, samples);

    // A bar's data as its client sends it (the snapshot's encoding).
    auto bar_data = [](std::vector<float> heights)
    {
        Axes               ax;
        std::vector<float> x(heights.size());
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = float(i);
        ipc::SnapshotSeriesState ss;
        EXPECT_TRUE(encode_snapshot_series_data(ax.bar(x, heights), ss));
        return ss.data;
    };
    const uint32_t BAR = index_of_type("bar");
    step("bar data", {model.set_series_data(id, BAR, bar_data({2.f, 4.f, 1.f, 3.f, 5.f}))});
    EXPECT_EQ(window.full, full);
    EXPECT_EQ(window.samples, samples + 1);

    // A box plot takes no new data in place (doc::apply_samples refuses a box
    // that has data): the window builds its figures again from the cache.
    auto box_data = [](std::vector<float> values)
    {
        Axes                     ax;
        ipc::SnapshotSeriesState ss;
        EXPECT_TRUE(encode_snapshot_series_data(ax.box_plot().add_box(1.f, values), ss));
        return ss.data;
    };
    allowed_rebuilds = 1;
    step("box data",
         {model.set_series_data(id, index_of_type("box"), box_data({2.f, 3.f, 3.f, 8.f, 1.f}))});
    EXPECT_EQ(window.full, full);
    EXPECT_EQ(window.samples, samples + 2);

    // Colour values in a diff that also builds the backend's figure again.
    ipc::DiffOp values;
    ASSERT_TRUE(
        model.set_series_color_values(id, index_of("scatter"), {4.f, 3.f, 2.f, 1.f, 0.f}, &values));
    ASSERT_TRUE(model.set_figure_style(id, "default", &op));
    step("style and colour values", {op, values});
    EXPECT_EQ(window.full, full);
    EXPECT_EQ(window.samples, samples + 3);

    step("bar data and a title",
         {model.set_series_data(id, BAR, bar_data({1.f, 1.f, 2.f, 3.f, 5.f})),
          model.set_axis_title(id, 0, "after")});
    EXPECT_EQ(window.full, full);
    EXPECT_EQ(window.samples, samples + 4);
}

TEST_F(DaemonDocuments, OpsOutsideTheDocumentStayDiffs)
{
    ipc::DiffOp knob;
    knob.type    = ipc::DiffOp::Type::SET_KNOB_VALUE;
    knob.str_val = "k";
    ipc::DiffOp fps;
    fps.type            = ipc::DiffOp::Type::SET_LIVE_FPS;
    fps.figure_id       = id;
    ipc::DiffOp unknown = model.set_axis_title(id + 99, 0, "nobody");
    // An append is the backend's own op: it never goes out as a diff.
    ipc::DiffOp append = model.append_series_data(id + 99, 0, {1.f, 2.f});
    const auto  rest   = publish({knob, fps, unknown, append});
    EXPECT_EQ(rest.ops.size(), 3u);
}

TEST_F(DaemonDocuments, AFigureNoWindowShowsIsBuiltWhenShown)
{
    ipc::StateDiffPayload diff, rest;
    diff.ops = {model.set_axis_title(id, 0, "unseen")};
    EXPECT_TRUE(model.window_updates(diff, 1, rest, [](uint64_t) { return false; }).empty());
    Window late;
    late.feed(ipc::document_messages(model.documents({id}).at(0), 1, 1, 1));
    ASSERT_TRUE(late.figure);
    EXPECT_TRUE(state_of(*late.figure) == state_of(*from_snapshot(model, id)));
}

// Streaming: an append sends the new points only, and a rolling window keeps
// the window's copy as long as the model's.
TEST_F(DaemonDocuments, AppendsSendOnlyTheNewPoints)
{
    const uint32_t     line = index_of("line");
    std::vector<float> big;
    for (int i = 0; i < 20000; ++i)
    {
        big.push_back(float(i));
        big.push_back(float(i % 7));
    }
    step("a long line", {model.set_series_data(id, line, big)});
    const size_t whole = window.sample_bytes;
    for (int k = 0; k < 5; ++k)
    {
        window.sample_bytes = 0;
        const float x       = 20000.f + float(k);
        step("append", {model.append_series_data(id, line, {x, 1.f, x + 0.5f, 2.f})});
        EXPECT_LT(window.sample_bytes * 100, whole) << "an append resent the series";
    }
    for (int k = 0; k < 5; ++k)
    {
        const float x = 30000.f + float(k);
        step("rolling append", {model.append_series_data(id, line, {x, 3.f}, 1000)});
    }
    const int full = window.full;
    step("scatter append", {model.append_series_data(id, index_of("scatter"), {9.f, 9.f})});
    EXPECT_EQ(window.full, full);

    // A long stream: the window's cache folds the appends instead of keeping
    // a buffer for each.
    auto cached = [&]
    {
        return std::count_if(window.cache.samples.begin(),
                             window.cache.samples.end(),
                             [&](const ipc::FigureSamples& s) { return s.series_index == 0; });
    };
    for (int k = 0; k < 4000; ++k)
    {
        const float x = 40000.f + float(k);
        publish({model.append_series_data(id, line, {x, 1.f, x + 0.2f, 2.f, x + 0.4f, 3.f})});
    }
    expect_same("a long stream");
    EXPECT_LT(cached(), 2000);
    for (int k = 0; k < 4000; ++k)
    {
        const float x = 50000.f + float(k);
        publish({model.append_series_data(id, line, {x, 1.f, x + 0.5f, 2.f}, 3000)});
    }
    expect_same("a long rolling stream");
    EXPECT_LT(cached(), 2000);
}

// A window's update touches only what changed: the series whose colour did
// not change keeps its GPU upload (is not marked dirty).
TEST_F(DaemonDocuments, AnUpdateLeavesOtherSeriesClean)
{
    for (const Series* s : ipc::figure_series(*window.figure))
        const_cast<Series*>(s)->clear_dirty();
    step("one colour", {model.set_series_color(id, index_of("line"), 1.f, 0.f, 0.f, 1.f)});
    step("a title", {model.set_axis_title(id, 0, "clean")});
    int dirty = 0;
    for (const Series* s : ipc::figure_series(*window.figure))
        dirty += s->is_dirty() ? 1 : 0;
    EXPECT_EQ(dirty, 1);
}

// The op types the tests above do not drive, each in turn: the window's
// figure must stay the one the old snapshot builds.
TEST_F(DaemonDocuments, EveryOtherOpMatchesTheSnapshot)
{
    const uint32_t LINE = index_of("line"), SCATTER = index_of("scatter");
    const uint32_t LINE3D = index_of_type("line3d"), BAR = index_of_type("bar");
    uint32_t       ax3d = 0, last2d = 0;
    {
        const auto  snap = model.snapshot({id});
        const auto& axes = snap.figures.at(0).axes;
        for (uint32_t i = 0; i < axes.size(); ++i)
            if (axes[i].is_3d)
                ax3d = i;
            else if (axes[i].twin_of < 0)
                last2d = i;   // a 2D axes with no twin yet
    }
    auto applied = [&](ipc::DiffOp op)
    {
        EXPECT_TRUE(model.apply_diff_op(op)) << int(op.type);
        return op;
    };
    ipc::DiffOp op;

    step("legend position",
         {applied(ipc::make_legend_position_op(id, LegendPosition::BottomLeft))});
    {
        auto sa    = model.snapshot({id}).figures.at(0).axes.at(0);
        sa.y_scale = 1;
        step("axis scale", {applied(ipc::make_axis_scale_op(id, 0, sa))});
    }
    step("draw style",
         {applied(ipc::make_series_draw_style_op(id,
                                                 0,
                                                 LINE,
                                                 DrawStyle::StepsMid,
                                                 DenseLineMode::Exact))});
    step("categories",
         {applied(ipc::make_series_categories_op(id, 0, BAR, {"a", "b", "c", "d", "e"}))});
    step("3D style",
         {model.update_series_style_3d(id,
                                       LINE3D,
                                       [](ipc::SnapshotSeriesState& s) { s.depth_shade = 0; })});
    step("3D light",
         {model.update_axes_light_3d(id,
                                     ax3d,
                                     [](ipc::SnapshotAxisState& a)
                                     {
                                         a.light_mode = 1;
                                         a.fog        = 0.25f;
                                     })});
    ASSERT_TRUE(model.update_series_colormap(
        id,
        SCATTER,
        [](ipc::SnapshotSeriesState& s) { s.colormap = 2; },
        &op));
    step("colormap", {op});
    ASSERT_TRUE(model.set_series_color_values(id, SCATTER, {0.f, 1.f, 2.f, 3.f, 4.f}, &op));
    step("colour values", {op});
    ASSERT_TRUE(model.set_bar_mode(id, 0, 1, &op));
    step("bar mode", {op});

    // A twin made by a client, as the Python handler announces it.
    bool          created = false;
    const int32_t tw      = model.add_twin_axes(id, last2d, &created);
    ASSERT_GE(tw, 0);
    ASSERT_TRUE(created);
    ipc::DiffOp add;
    add.type       = ipc::DiffOp::Type::ADD_AXES;
    add.figure_id  = id;
    add.axes_index = static_cast<uint32_t>(tw);
    add.f3         = double(last2d) + 1.0;
    step("a twin", {add});
    uint32_t on_twin = 0;
    step("a line on it",
         {model.add_series_with_diff(id, "on the new twin", "line", uint32_t(tw), on_twin)});
    step("its data", {model.set_series_data(id, on_twin, {0.f, 5.f, 1.f, 6.f, 2.f, 4.f})});
    step("its y label", {model.set_axis_ylabel(id, uint32_t(tw), "twin")});
}

// An app resends a chunked line whole, in blocks (the first replaces, the
// rest append): the window's cache keeps them and builds the same line.
TEST(WindowCache, AChunkedLineResentWholeBuildsTheSame)
{
    Figure             fig;
    auto&              line = fig.subplot(1, 1, 1).chunked_line();
    const size_t       n    = 2 * ipc::DOCUMENT_SAMPLE_BLOCK + 5;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = float(i);
        y[i] = float(i % 13);
    }
    line.append_batch(x, y);

    ipc::FigureDocument cache;
    for (int send = 0; send < 3; ++send)
    {
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        ASSERT_GT(d->samples.size(), 2u);
        if (send == 0)
            cache = *d;   // the first document
        else
        {
            cache.doc = d->doc;   // then the dirty series' samples
            for (auto& s : d->samples)
                cache.store(std::move(s));
        }
        EXPECT_EQ(cache.samples.size(), d->samples.size()) << "send " << send;
        auto built = ipc::build_figure(cache);
        ASSERT_TRUE(built);
        EXPECT_TRUE(state_of(*built) == state_of(fig)) << "send " << send;
        line.append_batch(std::vector<float>{float(n + send)}, std::vector<float>{1.f});
    }
}

// An app's box plot gets a box: the backend's figure cannot take the new
// samples in place, builds itself again with them, and keeps them.
TEST(AppFigures, NewBoxDataIsKept)
{
    daemon::FigureModel model;
    const uint64_t      id = model.create_figure("app");
    Figure              fig;
    auto&               box = fig.subplot(1, 1, 1).box_plot();
    box.add_box(1.f, std::vector<float>{1.f, 2.f, 3.f, 4.f});
    auto d = ipc::capture_figure_document(fig, id);
    ASSERT_TRUE(d);
    ASSERT_TRUE(model.attach_document(id, *d));

    box.add_box(2.f, std::vector<float>{5.f, 6.f, 9.f});
    auto blocks = ipc::series_samples(box, 0);
    ASSERT_EQ(blocks.size(), 1u);
    EXPECT_TRUE(model.store_document_samples(id, blocks[0]));
    ASSERT_TRUE(model.live_figure(id));
    EXPECT_TRUE(state_of(*model.live_figure(id)) == state_of(fig));
}
