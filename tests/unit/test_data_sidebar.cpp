// Tests for the Data sidebar (src/ui/data_sidebar/): the provider interface,
// search filtering and match counts, keyboard navigation, the plot-field
// action, the built-in log / CSV / topic adapters, the docked left panel
// zone in LayoutManager, and an ImGui draw smoke test.

#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_x_formula.hpp"
#include "core/data_binding.hpp"
#include "ui/data_sidebar/builtin_providers.hpp"
#include "ui/data_sidebar/data_sidebar.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/data_sidebar/palette_signals.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/imgui/popup_keys.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "ui/theme/theme.hpp"
#include "ui/topics/topics_panel.hpp"

using namespace spectra::ui::data_sidebar;
using spectra::Axes;
using spectra::Figure;
using spectra::LayoutManager;

namespace
{

// A provider with fixed sources that records plot calls.
class FakeProvider final : public DataProvider
{
   public:
    explicit FakeProvider(std::string id, std::string title, bool native_drag = false)
        : id_(std::move(id)), title_(std::move(title)), native_drag_(native_drag)
    {
    }

    std::string_view id() const override { return id_; }
    std::string_view title() const override { return title_; }

    void list_sources(std::vector<DataSource>& out) override
    {
        ++list_calls;
        for (const auto& s : sources)
            out.push_back(s);
    }

    PlotResult plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t) override
    {
        plotted.push_back({source_key, field_key});
        last_target = t;
        if (fail)
            return {false, "nope"};
        return {true, "plotted " + std::to_string(field_key)};
    }

    DragPayload drag_payload(uint64_t, uint64_t field_key) const override
    {
        if (!native_drag_)
            return {};
        DragPayload p;
        p.type = "FAKE";
        p.data.assign(1, static_cast<unsigned char>(field_key));
        return p;
    }

    std::string empty_hint() const override { return "nothing here"; }

    bool       can_plot_xy(uint64_t, uint64_t, uint64_t) const override { return xy; }
    bool       fits_xy(const Axes&) const override { return true; }
    PlotResult plot_xy(uint64_t, uint64_t x, uint64_t y, const PlotTarget&) override
    {
        xys.push_back({x, y});
        return {true, "plotted"};
    }
    bool                                       xy = false;
    std::vector<std::pair<uint64_t, uint64_t>> xys;

    std::vector<DataSource>                    sources;
    std::vector<std::pair<uint64_t, uint64_t>> plotted;
    PlotTarget                                 last_target;
    int                                        list_calls = 0;
    bool                                       fail       = false;

   private:
    std::string id_;
    std::string title_;
    bool        native_drag_ = false;
};

DataField field(std::string group, std::string name, uint64_t key)
{
    DataField f;
    f.group = std::move(group);
    f.name  = std::move(name);
    f.key   = key;
    return f;
}

// "flight.ulg": attitude/{roll,pitch} + gps/{lat,lon} ; "bench.ulg": alt
FakeProvider* add_logs(DataSidebarModel& model)
{
    auto p = std::make_unique<FakeProvider>("logs", "Log files");
    {
        DataSource s;
        s.name   = "flight.ulg";
        s.key    = 7;
        s.fields = {field("attitude", "roll", 0),
                    field("attitude", "pitch", 1),
                    field("gps", "lat", 2),
                    field("gps", "lon", 3)};
        p->sources.push_back(s);
    }
    {
        DataSource s;
        s.name   = "bench.ulg";
        s.key    = 9;
        s.fields = {field("", "alt", 0)};
        p->sources.push_back(s);
    }
    return static_cast<FakeProvider*>(model.add_provider(std::move(p)));
}

std::vector<std::string> labels(const DataSidebarModel& model)
{
    std::vector<std::string> out;
    for (const auto& r : model.rows())
        out.push_back(std::string(static_cast<size_t>(r.depth), ' ') + r.label);
    return out;
}

int find_row(const DataSidebarModel& model, const std::string& label)
{
    const auto& rows = model.rows();
    for (size_t i = 0; i < rows.size(); ++i)
    {
        if (rows[i].label == label)
            return static_cast<int>(i);
    }
    return -1;
}

std::string temp_path(const std::string& name)
{
    return (std::filesystem::temp_directory_path() / ("spectra_data_sidebar_" + name)).string();
}

}   // namespace

// ─── Matching ────────────────────────────────────────────────────────────────

TEST(DataSidebarQuery, CaseInsensitiveSubstringOverSourceAndField)
{
    const DataField f = field("vehicle_attitude", "q[0]", 0);
    EXPECT_TRUE(field_matches_query("flight.ulg", f, ""));
    EXPECT_TRUE(field_matches_query("flight.ulg", f, "   "));
    EXPECT_TRUE(field_matches_query("flight.ulg", f, "ATTITUDE"));
    EXPECT_TRUE(field_matches_query("flight.ulg", f, "q[0"));
    EXPECT_TRUE(field_matches_query("flight.ulg", f, "FLIGHT"));        // source name
    EXPECT_TRUE(field_matches_query("flight.ulg", f, "attitude/q"));    // across segments
    EXPECT_TRUE(field_matches_query("flight.ulg", f, "flight q[0]"));   // every term
    EXPECT_FALSE(field_matches_query("flight.ulg", f, "flight gps"));
    EXPECT_FALSE(field_matches_query("flight.ulg", f, "q[1]"));
}

// ─── Tree / filtering ────────────────────────────────────────────────────────

TEST(DataSidebarModel, BuildsTreeWithCollapsedGroups)
{
    DataSidebarModel model;
    auto*            logs = add_logs(model);
    model.add_provider(std::make_unique<FakeProvider>("empty", "Nothing"));
    model.refresh();
    EXPECT_EQ(logs->list_calls, 1);
    EXPECT_EQ(model.field_count(), 5u);
    EXPECT_EQ(model.source_count(), 2u);
    EXPECT_EQ(model.match_count(), 5u);
    EXPECT_FALSE(model.filtering());

    EXPECT_EQ(labels(model),
              (std::vector<std::string>{"Log files",
                                        " flight.ulg",
                                        "  attitude",
                                        "  gps",
                                        " bench.ulg",
                                        "  alt",
                                        "Nothing",
                                        " nothing here"}));
    const auto& rows = model.rows();
    EXPECT_EQ(rows[0].kind, RowKind::Provider);
    EXPECT_EQ(rows[0].count, 5u);
    EXPECT_EQ(rows[2].kind, RowKind::Group);
    EXPECT_EQ(rows[2].count, 2u);
    EXPECT_FALSE(rows[2].expanded);
    EXPECT_EQ(rows[5].kind, RowKind::Field);
    EXPECT_EQ(rows[7].kind, RowKind::Empty);

    // Expanding a group shows its fields one level deeper.
    model.toggle_expanded(2);
    EXPECT_EQ(labels(model)[3], "   roll");
    EXPECT_EQ(labels(model)[4], "   pitch");
    // Collapsing the provider hides everything under it.
    model.toggle_expanded(0);
    EXPECT_EQ(labels(model), (std::vector<std::string>{"Log files", "Nothing", " nothing here"}));
}

TEST(DataSidebarModel, RemoveProviderDropsItsRows)
{
    DataSidebarModel model;
    auto*            logs  = add_logs(model);
    auto*            other = model.add_provider(std::make_unique<FakeProvider>("empty", "Nothing"));
    model.refresh();
    model.select(1);   // a source row of the log provider
    ASSERT_EQ(model.selected(), 1);

    EXPECT_TRUE(model.remove_provider(logs));
    EXPECT_EQ(model.provider_count(), 1u);
    EXPECT_EQ(model.provider(0), other);
    EXPECT_EQ(labels(model), (std::vector<std::string>{"Nothing", " nothing here"}));
    EXPECT_EQ(model.selected(), -1);
    EXPECT_FALSE(model.remove_provider(logs));
}

TEST(DataSidebarModel, SearchFiltersLiveAndCountsMatches)
{
    DataSidebarModel model;
    add_logs(model);
    model.add_provider(std::make_unique<FakeProvider>("empty", "Nothing"));
    model.refresh();

    model.set_query("LA");   // gps/lat only ("alt" has no "la")
    EXPECT_TRUE(model.filtering());
    EXPECT_EQ(model.match_count(), 1u);
    // Providers / sources without matches are hidden; groups open while searching.
    EXPECT_EQ(labels(model),
              (std::vector<std::string>{"Log files", " flight.ulg", "  gps", "   lat"}));
    EXPECT_EQ(model.rows()[0].count, 1u);
    EXPECT_EQ(model.rows()[2].count, 1u);
    // The first match is selected, so Enter plots it.
    ASSERT_GE(model.selected(), 0);
    EXPECT_EQ(model.rows()[static_cast<size_t>(model.selected())].label, "lat");

    model.set_query("bench");   // source name matches all of its fields
    EXPECT_EQ(model.match_count(), 1u);
    EXPECT_EQ(labels(model), (std::vector<std::string>{"Log files", " bench.ulg", "  alt"}));

    model.set_query("zzz");
    EXPECT_EQ(model.match_count(), 0u);
    EXPECT_TRUE(model.rows().empty());

    model.set_query("");
    EXPECT_EQ(model.match_count(), 5u);
    EXPECT_EQ(model.rows().size(), 8u);
    // Collapse state survives a search.
    EXPECT_FALSE(model.rows()[2].expanded);
}

// ─── Keyboard navigation ─────────────────────────────────────────────────────

TEST(DataSidebarModel, KeyboardNavigationAndEnterPlots)
{
    DataSidebarModel model;
    auto*            logs = add_logs(model);
    model.add_provider(std::make_unique<FakeProvider>("empty", "Nothing"));
    Figure fig({.width = 320, .height = 240});
    Axes&  ax = fig.subplot(1, 1, 1);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes      = &ax;
            t.figure_id = 42;
            return t;
        });
    model.refresh();

    EXPECT_EQ(model.selected(), -1);
    model.move_selection(1);   // first row
    EXPECT_EQ(model.selected(), 0);
    model.move_selection(-5);   // clamped
    EXPECT_EQ(model.selected(), 0);
    model.move_selection(2);   // "attitude" group
    EXPECT_EQ(model.rows()[2].label, "attitude");
    EXPECT_EQ(model.selected(), 2);

    model.expand_selected();   // Right opens the group...
    EXPECT_TRUE(model.rows()[2].expanded);
    model.expand_selected();   // ...then steps into it
    EXPECT_EQ(model.rows()[static_cast<size_t>(model.selected())].label, "roll");

    model.move_selection(1);
    const PlotResult r = model.activate_selected();   // Enter
    EXPECT_TRUE(r.ok);
    ASSERT_EQ(logs->plotted.size(), 1u);
    EXPECT_EQ(logs->plotted[0], (std::pair<uint64_t, uint64_t>{7, 1}));   // flight.ulg / pitch
    EXPECT_EQ(logs->last_target.axes, &ax);
    EXPECT_EQ(logs->last_target.figure_id, 42u);
    EXPECT_EQ(model.status(), "plotted 1");
    EXPECT_FALSE(model.status_is_error());

    model.collapse_selected();   // Left on a field steps to its group
    EXPECT_EQ(model.rows()[static_cast<size_t>(model.selected())].label, "attitude");
    model.collapse_selected();   // ...then collapses it
    EXPECT_FALSE(model.rows()[2].expanded);
    model.activate_selected();   // Enter on a container toggles it
    EXPECT_TRUE(model.rows()[2].expanded);

    // The empty-hint row is skipped.
    model.move_selection(100);
    EXPECT_EQ(model.rows()[static_cast<size_t>(model.selected())].label, "Nothing");

    // Selection follows the row id across refreshes.
    model.select(static_cast<size_t>(find_row(model, "lon") >= 0 ? find_row(model, "lon") : 0));
    const std::string before = model.rows()[static_cast<size_t>(model.selected())].id;
    model.refresh();
    EXPECT_EQ(model.rows()[static_cast<size_t>(model.selected())].id, before);
}

TEST(DataSidebarModel, PlotFailuresSetErrorStatus)
{
    DataSidebarModel model;
    auto*            logs = add_logs(model);
    logs->fail            = true;
    model.refresh();
    const int alt = find_row(model, "alt");
    ASSERT_GE(alt, 0);
    EXPECT_FALSE(model.plot_row(static_cast<size_t>(alt)).ok);
    EXPECT_TRUE(model.status_is_error());
    EXPECT_EQ(model.status(), "nope");
    // Non-field rows and unknown providers do not reach the provider.
    EXPECT_FALSE(model.plot_row(0).ok);
    EXPECT_FALSE(model.plot_field(99, 0, 0, {}).ok);
    EXPECT_EQ(logs->plotted.size(), 1u);
}

// QA S2-16: the field menu offers "Plot in New Subplot / New Figure".  The
// host's placer makes the target and plots into it; without one, nothing
// is offered and plot_row_in() plots into the current target.
TEST(DataSidebarModel, PlotInNewSubplotOrFigureGoesThroughThePlacer)
{
    DataSidebarModel model;
    auto*            logs = add_logs(model);
    Figure           fig({.width = 320, .height = 240});
    Axes&            current = fig.subplot(2, 1, 1);
    Axes&            other   = fig.subplot(2, 1, 2);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes = &current;
            return t;
        });
    model.refresh();
    const int alt = find_row(model, "alt");
    ASSERT_GE(alt, 0);

    EXPECT_FALSE(model.has_placer());
    EXPECT_FALSE(model.plot_in(DataSidebarModel::PlotPlace::NewSubplot, {}).ok);
    EXPECT_TRUE(
        model.plot_row_in(static_cast<size_t>(alt), DataSidebarModel::PlotPlace::NewSubplot).ok);
    EXPECT_EQ(logs->last_target.axes, &current);

    std::vector<DataSidebarModel::PlotPlace> asked;
    model.set_placer(
        [&](DataSidebarModel::PlotPlace place, const DataSidebarModel::PlotFn& plot)
        {
            asked.push_back(place);
            if (place == DataSidebarModel::PlotPlace::NewFigure)
                return PlotResult{false, "no room"};
            PlotTarget t;
            t.axes      = &other;
            t.figure_id = 5;
            return plot(t);
        });
    EXPECT_TRUE(model.has_placer());
    EXPECT_TRUE(
        model.plot_row_in(static_cast<size_t>(alt), DataSidebarModel::PlotPlace::NewSubplot).ok);
    EXPECT_EQ(logs->last_target.axes, &other);
    EXPECT_EQ(logs->last_target.figure_id, 5u);
    EXPECT_EQ(model.status(), "plotted 0");

    const size_t plots = logs->plotted.size();
    EXPECT_FALSE(
        model.plot_row_in(static_cast<size_t>(alt), DataSidebarModel::PlotPlace::NewFigure).ok);
    EXPECT_EQ(logs->plotted.size(), plots);
    EXPECT_EQ(model.status(), "no room");
    EXPECT_TRUE(model.status_is_error());
    ASSERT_EQ(asked.size(), 2u);
    EXPECT_EQ(asked[1], DataSidebarModel::PlotPlace::NewFigure);

    // Not a field: the placer is not asked.
    EXPECT_FALSE(model.plot_row_in(0, DataSidebarModel::PlotPlace::NewFigure).ok);
    EXPECT_EQ(asked.size(), 2u);

    // Something that is not a row (a ROS topic's menu) uses the same places.
    Axes* got = nullptr;
    EXPECT_TRUE(model
                    .plot_in(DataSidebarModel::PlotPlace::NewSubplot,
                             [&](const PlotTarget& t)
                             {
                                 got = t.axes;
                                 return PlotResult{true, "plotted"};
                             })
                    .ok);
    EXPECT_EQ(got, &other);
}

TEST(DataSidebarModel, DragPayloadsNativeOrGeneric)
{
    DataSidebarModel model;
    auto*            generic = add_logs(model);
    auto*            native  = static_cast<FakeProvider*>(
        model.add_provider(std::make_unique<FakeProvider>("native", "Native", true)));
    DataSource s;
    s.name   = "src";
    s.key    = 3;
    s.fields = {field("", "x", 5)};
    native->sources.push_back(s);
    model.refresh();

    // Generic: plotted back through the model.
    const int alt = find_row(model, "alt");
    ASSERT_GE(alt, 0);
    const DragPayload g = model.drag_payload(static_cast<size_t>(alt));
    ASSERT_EQ(g.type, DATA_FIELD_DRAG_TYPE);
    ASSERT_EQ(g.data.size(), sizeof(DataFieldDragPayload));
    DataFieldDragPayload dp;
    std::memcpy(&dp, g.data.data(), sizeof(dp));
    EXPECT_EQ(dp.provider_index, 0u);
    EXPECT_EQ(dp.source_key, 9u);
    EXPECT_EQ(dp.field_key, 0u);
    EXPECT_TRUE(model.plot_payload(dp, {}).ok);
    ASSERT_EQ(generic->plotted.size(), 1u);
    EXPECT_EQ(generic->plotted[0], (std::pair<uint64_t, uint64_t>{9, 0}));

    // Native payload passes through; non-field rows have none.
    const int x = find_row(model, "x");
    ASSERT_GE(x, 0);
    EXPECT_EQ(model.drag_payload(static_cast<size_t>(x)).type, "FAKE");
    EXPECT_TRUE(model.drag_payload(0).empty());
}

// ─── Several fields ──────────────────────────────────────────────────────────

namespace
{

std::vector<std::string> selected_labels(const DataSidebarModel& model)
{
    std::vector<std::string> out;
    for (const size_t row : model.selected_fields())
        out.push_back(model.rows()[row].label);
    return out;
}

size_t row_named(const DataSidebarModel& model, const std::string& label)
{
    const int row = find_row(model, label);
    EXPECT_GE(row, 0) << label;
    return static_cast<size_t>(std::max(row, 0));
}

using Labels = std::vector<std::string>;

}   // namespace

TEST(DataSidebarSelection, CtrlClickTakesAFieldInAndOutAgain)
{
    DataSidebarModel model;
    add_logs(model);
    model.refresh();
    model.set_query("flight");
    model.select(row_named(model, "roll"));
    EXPECT_EQ(selected_labels(model), Labels{"roll"});
    EXPECT_EQ(model.selected_field_count(), 1u);

    model.toggle_field(row_named(model, "lon"));
    model.toggle_field(row_named(model, "lat"));
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "lat", "lon"}));
    EXPECT_EQ(model.selected_field_count(), 3u);
    EXPECT_TRUE(model.is_selected(row_named(model, "roll")));
    EXPECT_FALSE(model.is_selected(row_named(model, "pitch")));
    EXPECT_EQ(model.selected(), static_cast<int>(row_named(model, "lat")));

    // Out again; the keys go on from the nearest one that is left.
    model.toggle_field(row_named(model, "lat"));
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "lon"}));
    EXPECT_EQ(model.selected(), static_cast<int>(row_named(model, "lon")));
    model.toggle_field(row_named(model, "roll"));
    EXPECT_EQ(selected_labels(model), Labels{"lon"});
    model.toggle_field(row_named(model, "lon"));
    EXPECT_TRUE(model.selected_fields().empty());
    EXPECT_EQ(model.selected(), -1);

    // A plain click goes back to one, and a file is not one of several.
    model.toggle_field(row_named(model, "roll"));
    model.toggle_field(row_named(model, "pitch"));
    model.toggle_field(row_named(model, "flight.ulg"));
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch"}));
    model.select(row_named(model, "pitch"));
    EXPECT_EQ(selected_labels(model), Labels{"pitch"});
}

TEST(DataSidebarSelection, ShiftSelectsTheFieldsBetween)
{
    DataSidebarModel model;
    FakeProvider*    logs               = add_logs(model);
    logs->sources[0].fields[2].disabled = true;   // lat
    model.refresh();
    model.set_query("l");   // flight.ulg/… and bench.ulg/alt: all of them, unfolded

    // Over the row of a topic, without the field that cannot be plotted.
    model.select(row_named(model, "pitch"));
    model.extend_selection_to(row_named(model, "alt"));
    EXPECT_EQ(selected_labels(model), (Labels{"pitch", "lon", "alt"}));
    // The range starts where the plain click was, also upwards.
    model.extend_selection_to(row_named(model, "roll"));
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch"}));
    // A click on the field that cannot be plotted ends at the one before it.
    model.extend_selection_to(row_named(model, "lat"));
    EXPECT_EQ(selected_labels(model), Labels{"pitch"});
    model.extend_selection_to(row_named(model, "lon"));
    EXPECT_EQ(selected_labels(model), (Labels{"pitch", "lon"}));

    // Ctrl+Shift adds the range to what was selected.
    model.select(row_named(model, "roll"));
    model.toggle_field(row_named(model, "lon"));
    model.extend_selection_to(row_named(model, "alt"), true);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "lon", "alt"}));
}

TEST(DataSidebarSelection, ShiftArrowsGrowAndShrink)
{
    DataSidebarModel model;
    add_logs(model);
    model.refresh();
    model.set_query("flight");
    model.select(row_named(model, "roll"));
    model.extend_selection(1);
    model.extend_selection(1);   // over "gps"
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch", "lat"}));
    model.extend_selection(-1);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch"}));
    model.extend_selection(-1);
    EXPECT_EQ(selected_labels(model), Labels{"roll"});
    model.extend_selection(-1);   // there is none above
    EXPECT_EQ(selected_labels(model), Labels{"roll"});
    model.extend_selection(10);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch", "lat", "lon"}));
    // An arrow without Shift goes on from the end, with one row.
    model.move_selection(-1);
    EXPECT_EQ(selected_labels(model), Labels{"lat"});
}

TEST(DataSidebarSelection, CtrlASelectsTheFieldsShownOfOneFile)
{
    DataSidebarModel model;
    add_logs(model);
    model.refresh();
    model.select(row_named(model, "flight.ulg"));
    EXPECT_FALSE(model.select_file_fields()) << "its topics are folded";
    EXPECT_EQ(model.selected(), static_cast<int>(row_named(model, "flight.ulg")));

    model.toggle_expanded(row_named(model, "attitude"));
    EXPECT_TRUE(model.select_file_fields());
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch"}));
    model.toggle_expanded(row_named(model, "gps"));
    model.select(row_named(model, "lon"));
    EXPECT_TRUE(model.select_file_fields());
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch", "lat", "lon"}));
    EXPECT_EQ(model.selected(), static_cast<int>(row_named(model, "lon")));

    // What is folded or searched away is not selected any more.
    model.toggle_expanded(row_named(model, "gps"));
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch"}));
    model.set_query("roll");
    EXPECT_EQ(selected_labels(model), Labels{"roll"});
    model.set_query("");
    EXPECT_EQ(selected_labels(model), Labels{"roll"});
}

TEST(DataSidebarSelection, SeveralFieldsArePlottedAsOneStep)
{
    DataSidebarModel model;
    FakeProvider*    logs = add_logs(model);
    Figure           fig;
    Axes&            ax = fig.subplot(1, 1, 1);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes = &ax;
            return t;
        });
    std::vector<std::string> steps;
    int                      open = 0;
    model.set_undo_group(
        [&](const std::string& label, const std::function<void()>& change)
        {
            if (open++ == 0)
                steps.push_back(label);
            change();
            --open;
        });
    model.refresh();
    model.set_query("flight");
    model.select(row_named(model, "roll"));
    model.extend_selection_to(row_named(model, "lat"));

    EXPECT_TRUE(model.activate_selected().ok);
    using Calls = std::vector<std::pair<uint64_t, uint64_t>>;
    EXPECT_EQ(logs->plotted, (Calls{{7, 0}, {7, 1}, {7, 2}}));
    EXPECT_EQ(logs->last_target.axes, &ax);
    EXPECT_EQ(steps, Labels{"Plot 3 signals"});
    EXPECT_EQ(model.status(), "Plotted 3 signals");
    EXPECT_FALSE(model.status_is_error());

    // One that is gone does not keep the others from the plot.
    logs->plotted.clear();
    auto fields = model.fields_of(model.selected_fields());
    fields.insert(fields.begin() + 1, DataFieldDragPayload{99, 0, 0, 0});
    EXPECT_TRUE(model.plot_fields(fields, model.current_target()).ok);
    EXPECT_EQ(logs->plotted.size(), 3u);
    EXPECT_EQ(model.status(), "Plotted 3 of 4 signals: Unknown data source");
    EXPECT_TRUE(model.status_is_error());

    EXPECT_FALSE(model.plot_fields({}, model.current_target()).ok);
}

TEST(DataSidebarSelection, SeveralFieldsGoToOneNewSubplotOrEachToItsOwn)
{
    DataSidebarModel model;
    FakeProvider*    logs = add_logs(model);
    model.refresh();
    model.set_query("flight");
    model.select(row_named(model, "roll"));
    model.extend_selection_to(row_named(model, "lat"));
    const auto fields = model.fields_of(model.selected_fields());
    ASSERT_EQ(fields.size(), 3u);
    EXPECT_FALSE(model.can_plot_in_new_subplot(fields));

    Figure                   fig;
    Axes&                    dropped_on = fig.subplot(1, 1, 1);
    int                      made       = 0;
    std::vector<const Axes*> near;
    model.set_placer(
        [&](DataSidebarModel::PlotPlace, const DataSidebarModel::PlotFn& plot)
        {
            ++made;
            near.push_back(model.place_near().axes);
            return plot({});
        });
    EXPECT_TRUE(model.can_plot_in_new_subplot(fields));
    EXPECT_TRUE(model.plot_fields_in(fields, DataSidebarModel::PlotPlace::NewSubplot).ok);
    EXPECT_EQ(made, 1);
    EXPECT_EQ(logs->plotted.size(), 3u);

    PlotTarget target;
    target.axes = &dropped_on;
    made        = 0;
    near.clear();
    EXPECT_TRUE(model.plot_fields_apart(fields, target).ok);
    EXPECT_EQ(made, 3);
    EXPECT_EQ(near, (std::vector<const Axes*>(3, &dropped_on)));
    EXPECT_EQ(model.place_near().axes, nullptr);
    EXPECT_EQ(model.status(), "Plotted 3 signals");

    // Too many to see anything in them.
    const DataSidebarModel::Fields many(DataSidebarModel::MAX_NEW_SUBPLOTS + 1, fields[0]);
    made = 0;
    EXPECT_FALSE(model.plot_fields_apart(many).ok);
    EXPECT_EQ(made, 0);
    EXPECT_TRUE(model.status_is_error());
}

TEST(DataSidebarSelection, ADragTakesAllSelectedFieldsAlong)
{
    DataSidebarModel model;
    add_logs(model);
    model.refresh();
    model.set_query("flight");
    model.select(row_named(model, "pitch"));
    model.extend_selection_to(row_named(model, "lon"));
    const auto        fields = model.fields_of(model.selected_fields());
    const DragPayload p      = DataSidebarModel::drag_payload(fields);
    EXPECT_EQ(p.type, DATA_FIELD_DRAG_TYPE);
    ASSERT_EQ(p.data.size(), 3 * sizeof(DataFieldDragPayload));
    std::vector<DataFieldDragPayload> out(3);
    std::memcpy(out.data(), p.data.data(), p.data.size());
    EXPECT_EQ(out[0].field_key, 1u);
    EXPECT_EQ(out[1].field_key, 2u);
    EXPECT_EQ(out[2].field_key, 3u);
    EXPECT_EQ(out[2].source_key, 7u);
    EXPECT_TRUE(DataSidebarModel::drag_payload(DataSidebarModel::Fields{}).empty());
}

TEST(DataSidebarSelection, EnterPlotsWhatIsMissingAndThenRemovesAll)
{
    const std::string path = temp_path("several.csv");
    std::ofstream(path) << "t,a,b,c\n0,1,2,3\n1,2,3,4\n";
    DataSidebarModel model;
    CsvProvider*     csv = install_builtin_providers(model, {});
    ASSERT_NE(csv->open_file(path), 0u);
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes = &ax;
            return t;
        });
    const auto owns = [&](const spectra::Series* s)
    { return std::ranges::any_of(ax.series(), [&](const auto& own) { return own.get() == s; }); };
    model.set_series_hooks(owns,
                           [&](spectra::AxesBase*, spectra::Series* s)
                           {
                               for (size_t i = 0; i < ax.series().size(); ++i)
                                   if (ax.series()[i].get() == s)
                                   {
                                       ax.remove_series(i);
                                       return;
                                   }
                           });
    model.refresh();
    ASSERT_TRUE(model.toggle_row(row_named(model, "b")).ok);
    model.select(row_named(model, "a"));
    model.extend_selection_to(row_named(model, "c"));
    const auto fields = model.fields_of(model.selected_fields());
    ASSERT_EQ(fields.size(), 3u);
    EXPECT_EQ(model.plotted_count(fields), 1u);

    EXPECT_TRUE(model.toggle_fields(fields).ok);
    EXPECT_EQ(ax.series().size(), 3u) << "b was plotted a second time";
    EXPECT_EQ(model.plotted_count(fields), 3u);
    EXPECT_TRUE(model.toggle_fields(fields).ok);
    EXPECT_TRUE(ax.series().empty());
    EXPECT_EQ(model.status(), "Removed 3 signals from the plot");
    std::filesystem::remove(path);
}

// ─── Built-in providers ──────────────────────────────────────────────────────

TEST(DataSidebarProviders, LogFilesListAndPlot)
{
    spectra::ui::logs::LogBrowserPanel panel;
    ASSERT_TRUE(
        panel.open_file(std::string(SPECTRA_SOURCE_DIR) + "/tests/data/ulog/px4_fixture.ulg"))
        << panel.status();
    panel.set_visible(false);

    DataSidebarModel     model;
    int                  opened = 0;
    BuiltinProviderHooks hooks;
    hooks.log_panel       = &panel;
    hooks.open_log_dialog = [&]() { ++opened; };
    CsvProvider* csv      = install_builtin_providers(model, hooks);
    ASSERT_NE(csv, nullptr);
    ASSERT_EQ(model.provider_count(), 2u);   // logs, csv (no topics panel)
    DataProvider* logs = model.find_provider("logs");
    ASSERT_NE(logs, nullptr);
    model.refresh();

    const auto& srcs = model.sources(0);
    ASSERT_EQ(srcs.size(), 1u);
    EXPECT_EQ(srcs[0].name, "px4_fixture.ulg");
    EXPECT_EQ(srcs[0].detail, "ULog");

    // Search finds the field; Enter plots it into the target axes.
    Figure fig({.width = 640, .height = 480});
    Axes&  ax = fig.subplot(1, 1, 1);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes = &ax;
            return t;
        });
    model.set_query("sensor gyro_rad[2]");
    EXPECT_EQ(model.match_count(), 1u);
    ASSERT_GE(model.selected(), 0);
    const DataRow& row = model.rows()[static_cast<size_t>(model.selected())];
    EXPECT_EQ(row.label, "gyro_rad[2]");
    EXPECT_EQ(model.sources(0)[row.source].fields[row.field].group, "sensor_combined");

    // Dragging uses the Log Browser's own payload, so its drop target plots it.
    const DragPayload dp = model.drag_payload(static_cast<size_t>(model.selected()));
    EXPECT_EQ(dp.type, spectra::ui::logs::LOG_FIELD_DRAG_TYPE);

    EXPECT_TRUE(model.activate_selected().ok) << model.status();
    // The field first, then the log's event lines (its two warnings).
    ASSERT_GE(ax.series().size(), 1u);
    EXPECT_EQ(ax.series()[0]->label(), "sensor_combined/gyro_rad[2]");
    for (size_t i = 1; i < ax.series().size(); ++i)
        EXPECT_TRUE(ax.series()[i]->is_reference_line());

    // Provider actions: open dialog, details window, close.
    EXPECT_EQ(logs->open_label(), "Open Log...");
    logs->open();
    EXPECT_EQ(opened, 1);
    logs->open_details();
    EXPECT_TRUE(panel.is_visible());
    EXPECT_TRUE(logs->close_source(srcs[0].key));
    model.refresh();
    EXPECT_TRUE(model.sources(0).empty());
    EXPECT_TRUE(panel.files().empty());
}

TEST(DataSidebarProviders, CsvColumnsPlotAgainstFirstColumn)
{
    const std::string path = temp_path("data.csv");
    {
        std::ofstream out(path);
        out << "time,speed,temp\n0,1,20\n1,2,21\n2,4,22\n";
    }

    DataSidebarModel     model;
    BuiltinProviderHooks hooks;
    CsvProvider*         csv = install_builtin_providers(model, hooks);
    ASSERT_NE(csv, nullptr);
    spectra::CsvData bad;
    bad.error = "broken";
    EXPECT_EQ(csv->add_file("bad.csv", bad), 0u);
    const uint64_t id = csv->open_file(path);
    ASSERT_NE(id, 0u);
    // Re-opening renews the entry.
    const uint64_t id2 = csv->open_file(path);
    EXPECT_EQ(id2, id);
    EXPECT_EQ(csv->files().size(), 1u);
    model.refresh();

    const auto& srcs = model.sources(0);
    ASSERT_EQ(srcs.size(), 1u);
    EXPECT_EQ(srcs[0].name, "spectra_data_sidebar_data.csv");
    EXPECT_EQ(srcs[0].detail, "3 rows");
    ASSERT_EQ(srcs[0].fields.size(), 3u);
    EXPECT_EQ(srcs[0].fields[1].name, "speed");
    EXPECT_EQ(srcs[0].fields[0].detail, "x");

    Figure     fig({.width = 640, .height = 480});
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget t;
    t.axes = &ax;

    // No target axes: error, nothing added.
    EXPECT_FALSE(model.plot_field(0, id2, 1, {}).ok);
    EXPECT_TRUE(model.status_is_error());

    ASSERT_TRUE(model.plot_field(0, id2, 1, t).ok) << model.status();
    ASSERT_EQ(ax.series().size(), 1u);
    auto* line = dynamic_cast<spectra::LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->label(), "speed");
    EXPECT_EQ(ax.xlabel(), "time");
    ASSERT_EQ(line->x_data().size(), 3u);
    EXPECT_FLOAT_EQ(line->x_data()[2], 2.0f);
    EXPECT_FLOAT_EQ(line->y_data()[2], 4.0f);
    EXPECT_FALSE(line->data_binding().empty());

    // The x column itself is plotted against row number: not next to series
    // against that column, which it would squeeze.
    EXPECT_FALSE(model.plot_field(0, id2, 0, t).ok);
    EXPECT_NE(model.status().find("time is the X column"), std::string::npos) << model.status();
    EXPECT_EQ(ax.series().size(), 1u);
    Axes& empty = fig.subplot(2, 1, 2);
    t.axes      = &empty;
    ASSERT_TRUE(model.plot_field(0, id2, 0, t).ok);
    auto* idx = dynamic_cast<spectra::LineSeries*>(empty.series()[0].get());
    ASSERT_NE(idx, nullptr);
    EXPECT_FLOAT_EQ(idx->x_data()[1], 1.0f);

    EXPECT_FALSE(model.plot_field(0, id2, 9, t).ok);   // unknown column
    EXPECT_FALSE(model.plot_field(0, 999, 0, t).ok);   // unknown file
    // CSV fields have no native drop target: generic payload.
    model.set_query("temp");
    ASSERT_GE(model.selected(), 0);
    EXPECT_EQ(model.drag_payload(static_cast<size_t>(model.selected())).type, DATA_FIELD_DRAG_TYPE);

    EXPECT_TRUE(csv->close_source(id2));
    EXPECT_TRUE(csv->files().empty());
    std::filesystem::remove(path);
}

// A reopened workspace: its data files are listed, and read once clicked.
TEST(DataSidebarProviders, FilesOfAWorkspaceAreListedUntilTheyAreOpened)
{
    const std::string path = temp_path("unloaded.csv");
    {
        std::ofstream out(path);
        out << "time,speed\n0,1\n1,2\n";
    }
    DataSidebar                        sidebar;
    std::vector<std::string>           opened;
    spectra::ui::logs::LogBrowserPanel panel;
    BuiltinProviderHooks               hooks;
    hooks.log_panel  = &panel;
    hooks.open_file  = [&](const std::string& p) { opened.push_back(p); };
    CsvProvider* csv = install_builtin_providers(sidebar.model(), hooks);
    sidebar.set_csv_provider(csv);
    const std::string gone = temp_path("flight.ulg");
    sidebar.add_unloaded_files({path, gone, temp_path("notes.pdf")});
    sidebar.model().refresh();

    const auto& logs = sidebar.model().sources(0);
    ASSERT_EQ(logs.size(), 1u);
    EXPECT_EQ(logs[0].name, "spectra_data_sidebar_flight.ulg");
    const auto& files = sidebar.model().sources(1);
    ASSERT_EQ(files.size(), 1u);
    EXPECT_EQ(files[0].name, "spectra_data_sidebar_unloaded.csv");
    EXPECT_EQ(files[0].detail, "not loaded");
    EXPECT_EQ(files[0].state, DataSource::State::NotLoaded);
    const std::vector<std::string> all{gone, path};
    EXPECT_EQ(sidebar.files(), all) << "saved again although they were not read";

    EXPECT_TRUE(csv->set_source_running(files[0].key, true));
    EXPECT_EQ(opened, std::vector<std::string>{path});
    ASSERT_NE(csv->open_file(path), 0u);
    sidebar.model().refresh();
    ASSERT_EQ(sidebar.model().sources(1).size(), 1u);
    EXPECT_EQ(sidebar.model().sources(1)[0].state, DataSource::State::Static);
    EXPECT_EQ(sidebar.files(), all);

    // Close takes one off the list.
    EXPECT_TRUE(sidebar.model().provider(0)->close_source(logs[0].key));
    sidebar.model().refresh();
    EXPECT_TRUE(sidebar.model().sources(0).empty());
    std::filesystem::remove(path);
}

TEST(DataSidebarProviders, FilesOfOneNameShowTheirFolder)
{
    const std::string root = temp_path("runs");
    for (const char* run : {"run1", "run2"})
    {
        std::filesystem::create_directories(std::filesystem::path(root) / run);
        std::ofstream(std::filesystem::path(root) / run / "imu.csv", std::ios::binary)
            << "t,ax\n0,1\n1,2\n";
    }
    std::ofstream(std::filesystem::path(root) / "gps.csv") << "t,lat\n0,1\n";

    DataSidebarModel model;
    CsvProvider*     csv = install_builtin_providers(model, {});
    std::string      files[3];
    const char*      names[] = {"run1/imu.csv", "run2/imu.csv", "gps.csv"};
    for (int i = 0; i < 3; ++i)
    {
        files[i] = (std::filesystem::path(root) / names[i]).generic_string();
        ASSERT_NE(csv->open_file(files[i]), 0u);
    }
    model.refresh();
    const auto& srcs = model.sources(0);
    ASSERT_EQ(srcs.size(), 3u);
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_EQ(srcs[i].name, names[i]);
        EXPECT_NE(srcs[i].tooltip.find(files[i]), std::string::npos) << srcs[i].tooltip;
    }
    EXPECT_NE(srcs[0].tooltip.find("2 rows, 13 bytes"), std::string::npos) << srcs[0].tooltip;

    // A column of one run is not that of the other; a series of an earlier
    // version, which names no folder, is still found.
    const std::string first  = csv->field_binding(srcs[0].key, 1);
    const std::string second = csv->field_binding(srcs[1].key, 1);
    EXPECT_FALSE(spectra::same_csv_binding(first, second));
    EXPECT_TRUE(spectra::same_csv_binding("csv://imu.csv?x=t#ax", second));
    EXPECT_FALSE(spectra::same_csv_binding("csv://imu.csv?x=t#ay", second));
    std::filesystem::remove_all(root);
}

// Opened again after it was written anew, a file keeps its rows in the panel:
// the marks of what is plotted from it, and the X column.
TEST(DataSidebarProviders, AChangedCsvKeepsItsEntry)
{
    const std::string path = temp_path("live.csv");
    std::ofstream(path) << "n,t,v\n0,10,5\n1,11,6\n";
    DataSidebarModel model;
    CsvProvider*     csv = install_builtin_providers(model, {});
    const uint64_t   id  = csv->open_file(path);
    ASSERT_TRUE(csv->set_x_column(id, 1));
    EXPECT_FALSE(csv->curves_outdated(path));
    model.refresh();
    EXPECT_TRUE(model.sources(0).at(0).warning.empty()) << model.sources(0).at(0).warning;

    std::ofstream(path) << "n,t,v\n0,10,5\n1,11,6\n2,12,7\n";
    EXPECT_TRUE(csv->curves_outdated(path));
    model.refresh();
    EXPECT_NE(model.sources(0).at(0).warning.find("has changed"), std::string::npos)
        << model.sources(0).at(0).warning;

    EXPECT_EQ(csv->open_file(path), id);
    EXPECT_EQ(csv->file_x_column(id), 1);
    model.refresh();
    ASSERT_EQ(model.sources(0).size(), 1u);
    EXPECT_EQ(model.sources(0)[0].detail, "3 rows");
    EXPECT_TRUE(model.sources(0)[0].warning.empty()) << model.sources(0)[0].warning;
    EXPECT_TRUE(csv->curves_outdated(path)) << "read again, but its curves were not";
    csv->curves_reloaded(path);
    EXPECT_FALSE(csv->curves_outdated(path));

    // Other columns: another table.
    std::ofstream(path) << "t,w\n0,1\n";
    EXPECT_NE(csv->open_file(path), id);
    std::filesystem::remove(path);
}

// Two sheets of a workbook stand side by side.
TEST(DataSidebarProviders, EachTableOfAFileHasItsEntry)
{
    const auto table = [](const std::string& name, int rows)
    {
        spectra::CsvData data =
            spectra::parse_csv_text("t,v\n" + std::string(rows == 2 ? "0,1\n" : "") + "1,2\n");
        data.options.table = name;
        return data;
    };
    DataSidebarModel model;
    CsvProvider*     csv   = install_builtin_providers(model, {});
    const uint64_t   first = csv->add_file("/d/book.xlsx", table("Run 1", 1));
    const uint64_t   other = csv->add_file("/d/book.xlsx", table("Run 2", 1));
    EXPECT_NE(first, other);
    EXPECT_EQ(csv->add_file("/d/book.xlsx", table("Run 1", 2)), first);
    model.refresh();
    ASSERT_EQ(model.sources(0).size(), 2u);
    EXPECT_EQ(model.sources(0)[0].name, "book.xlsx: Run 1");
    EXPECT_EQ(model.sources(0)[0].detail, "2 rows");
    EXPECT_EQ(model.sources(0)[1].name, "book.xlsx: Run 2");
    EXPECT_NE(csv->field_binding(other, 1).find("table:Run 2"), std::string::npos)
        << csv->field_binding(other, 1);
    const std::string name = "Run 2";
    EXPECT_EQ(csv->file_id("/d/book.xlsx"), first);
    EXPECT_EQ(csv->file_id("/d/book.xlsx", &name), other);
    std::vector<std::string> files;
    csv->list_files(files);
    EXPECT_EQ(files.size(), 1u);

    // Closing one leaves the other, and it can come back.
    EXPECT_TRUE(csv->close_source(first));
    EXPECT_TRUE(csv->reopen_source(first));
    EXPECT_EQ(csv->files().size(), 2u);
    // The file has only one table now.
    EXPECT_NE(csv->add_file("/d/book.xlsx", table("", 1)), 0u);
    EXPECT_EQ(csv->files().size(), 2u);
    // One that was only looked at goes, and does not come back.
    csv->remove_file(other);
    ASSERT_EQ(csv->files().size(), 1u);
    EXPECT_EQ(csv->files()[0].id, first);
    EXPECT_FALSE(csv->reopen_source(other));
}

TEST(DataSidebarProviders, CsvColumnsPlotAgainstChosenXColumn)
{
    // QA S1-02: the X picked in the Column Picker (time_s) was ignored by the
    // sidebar, which always plotted against column 0 (sample).
    const std::string path = temp_path("x_second.csv");
    {
        std::ofstream out(path);
        out << "sample,time_s,value\n0,100,5\n1,100.5,6\n2,101,7\n";
    }
    DataSidebarModel     model;
    BuiltinProviderHooks hooks;
    CsvProvider*         csv = install_builtin_providers(model, hooks);
    ASSERT_NE(csv, nullptr);
    const uint64_t id = csv->open_file(path);
    ASSERT_NE(id, 0u);
    EXPECT_EQ(csv->file_id(path), id);
    EXPECT_EQ(csv->file_id("other.csv"), 0u);
    EXPECT_EQ(csv->file_x_column(id), 0);

    EXPECT_TRUE(csv->set_x_column(id, 1));
    EXPECT_FALSE(csv->set_x_column(id, 7));    // no such column
    EXPECT_FALSE(csv->set_x_column(999, 1));   // no such file
    EXPECT_EQ(csv->file_x_column(id), 1);
    model.refresh();
    const auto& fields = model.sources(0)[0].fields;
    ASSERT_EQ(fields.size(), 3u);
    EXPECT_EQ(fields[0].detail, "");
    EXPECT_EQ(fields[1].detail, "x");

    Figure     fig({.width = 640, .height = 480});
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget t;
    t.axes = &ax;
    ASSERT_TRUE(model.plot_field(0, id, 2, t).ok) << model.status();
    auto* line = dynamic_cast<spectra::LineSeries*>(ax.series()[0].get());
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(ax.xlabel(), "time_s");
    ASSERT_EQ(line->x_data().size(), 3u);
    EXPECT_DOUBLE_EQ(line->x_offset() + line->x_data()[2], 101.0);

    // Back to the row number.
    EXPECT_TRUE(csv->set_x_column(id, -1));
    ASSERT_TRUE(model.plot_field(0, id, 2, t).ok);
    auto* by_row = dynamic_cast<spectra::LineSeries*>(ax.series()[1].get());
    ASSERT_NE(by_row, nullptr);
    EXPECT_FLOAT_EQ(by_row->x_data()[2], 2.0f);
    std::filesystem::remove(path);
}

// The user chose how the dates are read: that holds when the file is read again.
TEST(DataSidebarProviders, AComputedXKeepsItsDateOrder)
{
    const std::string path = temp_path("two_dates.csv");
    std::ofstream(path) << "day,ms,v\n01/02/2024,500,1\n02/02/2024,0,2\n";
    DataSidebarModel model;
    CsvProvider*     csv = install_builtin_providers(model, {});
    const uint64_t   id  = csv->open_file(path);
    auto             data =
        spectra::csv_with_date_order(spectra::parse_csv(path), 0, spectra::CsvDateOrder::DayFirst);
    csv->replace_data(path,
                      std::make_shared<const spectra::CsvData>(
                          spectra::csv_with_x_formula(data, "day + ms / 1e3", "Time")));
    ASSERT_TRUE(csv->set_x_column(id, 3));
    const std::string before = csv->field_binding(id, 2);
    EXPECT_NE(before.find("dates=dmy"), std::string::npos) << before;
    ASSERT_EQ(csv->open_file(path), id);
    EXPECT_EQ(csv->field_binding(id, 2), before);
    std::filesystem::remove(path);
}

// The Column Picker made x from two columns.
TEST(DataSidebarProviders, CsvColumnsPlotAgainstAComputedX)
{
    const std::string path = temp_path("two_columns.csv");
    std::ofstream(path) << "sec,nanosec,v\n100,250000000,5\n100,750000000,6\n";
    DataSidebarModel  model;
    CsvProvider*      csv     = install_builtin_providers(model, {});
    const uint64_t    id      = csv->open_file(path);
    const std::string formula = "sec + nanosec / 1e9";
    csv->replace_data(
        path,
        std::make_shared<const spectra::CsvData>(
            spectra::csv_with_x_formula(spectra::parse_csv(path), formula, "Time (s)")));
    ASSERT_TRUE(csv->set_x_column(id, 3));
    model.refresh();
    const auto& fields = model.sources(0).at(0).fields;
    ASSERT_EQ(fields.size(), 4u);
    EXPECT_EQ(fields[3].name, "Time (s)");
    EXPECT_EQ(fields[3].detail, "x, computed");
    EXPECT_EQ(fields[0].detail, "");

    Figure     fig({.width = 640, .height = 480});
    Axes&      ax = fig.subplot(1, 1, 1);
    PlotTarget t;
    t.axes = &ax;
    ASSERT_TRUE(model.plot_field(0, id, 2, t).ok) << model.status();
    const auto x_of = [&](size_t series, size_t i)
    {
        const auto& line = dynamic_cast<const spectra::LineSeries&>(*ax.series().at(series));
        return line.x_offset() + line.x_at(i);
    };
    EXPECT_DOUBLE_EQ(x_of(0, 1), 100.75);
    EXPECT_EQ(ax.xlabel(), "Time (s)");
    EXPECT_EQ(ax.series()[0]->data_binding(), csv->field_binding(id, 2));

    // The file grew: read again, it is the same entry with the same x.
    std::ofstream(path) << "sec,nanosec,v\n100,250000000,5\n100,750000000,6\n101,5e8,7\n";
    EXPECT_EQ(csv->open_file(path), id);
    EXPECT_EQ(csv->file_x_column(id), 3);
    ASSERT_TRUE(model.plot_field(0, id, 2, t).ok) << model.status();
    EXPECT_DOUBLE_EQ(x_of(1, 2), 101.5);

    // Another x, and back.
    ASSERT_TRUE(csv->set_x_column(id, 0));
    model.refresh();
    EXPECT_EQ(model.sources(0).at(0).fields[3].detail, "computed");
    ASSERT_TRUE(csv->set_x_column(id, 3));

    // A column that it was made from is gone.
    std::ofstream(path) << "sec,v\n1,5\n2,6\n";
    const uint64_t other = csv->open_file(path);
    EXPECT_NE(other, id);
    EXPECT_EQ(csv->file_x_column(other), 0);
    std::filesystem::remove(path);
}

TEST(DataSidebarModel, ActivatingAPlottedFieldRemovesItsSeries)
{
    const std::string path = temp_path("toggle.csv");
    {
        std::ofstream f(path);
        f << "t,a,label\n";
        for (int i = 0; i < 100; ++i)
            f << i << ',' << i + 1 << ",part" << i << '\n';
    }
    DataSidebarModel     model;
    BuiltinProviderHooks hooks;
    CsvProvider*         csv = install_builtin_providers(model, hooks);
    ASSERT_NE(csv, nullptr);
    ASSERT_NE(csv->open_file(path), 0u);
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes = &ax;
            return t;
        });
    std::vector<spectra::Series*> removed;
    model.set_series_hooks(
        [&](const spectra::Series* s)
        {
            for (const auto& own : ax.series())
            {
                if (own.get() == s)
                    return true;
            }
            return false;
        },
        [&](spectra::AxesBase*, spectra::Series* s) { removed.push_back(s); });
    model.refresh();
    model.set_query("a");   // filtering expands everything

    size_t a_row     = model.rows().size();
    size_t label_row = model.rows().size();
    for (size_t i = 0; i < model.rows().size(); ++i)
    {
        if (model.rows()[i].kind != RowKind::Field)
            continue;
        if (model.rows()[i].label == "a")
            a_row = i;
        if (model.rows()[i].label == "label")
            label_row = i;
    }
    ASSERT_LT(a_row, model.rows().size());
    EXPECT_EQ(model.plotted_series(a_row), nullptr);

    // First activation plots and marks the field with its series.
    EXPECT_TRUE(model.toggle_row(a_row).ok);
    ASSERT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(model.plotted_series(a_row), ax.series()[0].get());

    // Second activation asks the host to remove exactly that series.
    EXPECT_TRUE(model.toggle_row(a_row).ok);
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_EQ(removed[0], ax.series()[0].get());
    EXPECT_EQ(model.plotted_series(a_row), nullptr);

    // A series the user deleted elsewhere stops being marked.
    ax.clear_series();
    EXPECT_TRUE(model.toggle_row(a_row).ok);
    ASSERT_EQ(ax.series().size(), 1u);
    ax.clear_series();
    model.drop_dead_series();
    EXPECT_EQ(model.plotted_series(a_row), nullptr);

    // Nor is a new series at the address of the deleted one: activating the
    // field plots it, and leaves the other series alone.
    EXPECT_TRUE(model.toggle_row(a_row).ok);
    ASSERT_EQ(ax.series().size(), 1u);
    auto* other = dynamic_cast<spectra::LineSeries*>(ax.series()[0].get());
    ASSERT_NE(other, nullptr);
    std::destroy_at(other);
    std::construct_at(other);
    model.drop_dead_series();
    EXPECT_EQ(model.plotted_series(a_row), nullptr);
    EXPECT_TRUE(model.toggle_row(a_row).ok);
    EXPECT_EQ(removed.size(), 1u);
    EXPECT_EQ(ax.series().size(), 2u);

    // A text column with many different texts is listed but cannot be plotted.
    if (label_row < model.rows().size())
    {
        EXPECT_FALSE(model.toggle_row(label_row).ok);
        EXPECT_TRUE(model.status_is_error());
    }
    std::filesystem::remove(path);
}

TEST(DataSidebarModel, ATextColumnWithFewWordsIsPlottedAsStates)
{
    const std::string path = temp_path("words.csv");
    std::ofstream(path) << "t,state,part\n0,OK,a\n1,FAULT,b\n2,FAULT,c\n3,OK,d\n";
    DataSidebarModel model;
    CsvProvider*     csv = install_builtin_providers(model, BuiltinProviderHooks{});
    const uint64_t   id  = csv->open_file(path);
    model.refresh();
    const auto& state = model.sources(0).at(0).fields.at(1);
    EXPECT_EQ(state.detail, "2 states");
    EXPECT_FALSE(state.disabled);

    Figure     fig;
    PlotTarget t;
    t.axes = &fig.subplot(1, 1, 1);
    ASSERT_TRUE(model.plot_field(0, id, 1, t).ok) << model.status();
    const auto* strip = dynamic_cast<const spectra::StateSeries*>(t.axes->series().at(0).get());
    ASSERT_NE(strip, nullptr);
    EXPECT_EQ(strip->name_at(2), "FAULT");
    EXPECT_EQ(strip->label(), "state");
    EXPECT_EQ(strip->data_binding(), csv->field_binding(id, 1));
    std::filesystem::remove(path);
}

TEST(DataSidebarModel, FieldPlottedByTheColumnPickerCountsAsPlotted)
{
    // QA S1-05: a column plotted from the Column Picker had no dot in the
    // sidebar, and Enter on it added a second, identical series.
    const std::string path = temp_path("picker.csv");
    {
        std::ofstream f(path);
        f << "t,a,b\n0,1,5\n1,2,6\n2,3,7\n";
    }
    DataSidebarModel     model;
    BuiltinProviderHooks hooks;
    CsvProvider*         csv = install_builtin_providers(model, hooks);
    ASSERT_NE(csv, nullptr);
    const uint64_t id = csv->open_file(path);
    ASSERT_NE(id, 0u);
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    model.set_target_provider(
        [&]()
        {
            PlotTarget t;
            t.axes = &ax;
            return t;
        });
    std::vector<spectra::Series*> removed;
    model.set_series_hooks(
        [&](const spectra::Series* s)
        {
            return std::any_of(ax.series().begin(),
                               ax.series().end(),
                               [s](const auto& own) { return own.get() == s; });
        },
        [&](spectra::AxesBase*, spectra::Series* s) { removed.push_back(s); });
    model.set_series_finder(
        [&](const std::string& binding) -> std::pair<spectra::AxesBase*, spectra::Series*>
        {
            for (const auto& s : ax.series())
            {
                if (s->data_binding() == binding)
                    return {&ax, s.get()};
            }
            return {nullptr, nullptr};
        });

    // The picker plots a against t, and b against the row number.
    spectra::CsvPlotRequest request;
    request.path   = path;
    request.data   = csv->files().front().data;
    request.x_col  = 0;
    request.y_cols = {1};
    ASSERT_EQ(spectra::plot_csv_selection(fig, &ax, request), 1u);
    model.refresh();
    model.set_query("a");
    size_t a_row = model.rows().size();
    for (size_t i = 0; i < model.rows().size(); ++i)
    {
        if (model.rows()[i].kind == RowKind::Field && model.rows()[i].label == "a")
            a_row = i;
    }
    ASSERT_LT(a_row, model.rows().size());
    EXPECT_EQ(model.plotted_series(a_row), ax.series()[0].get()) << "marked with its dot";

    // Enter takes it off the plot instead of adding a duplicate.
    EXPECT_TRUE(model.toggle_row(a_row).ok);
    EXPECT_EQ(ax.series().size(), 1u);
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_EQ(removed[0], ax.series()[0].get());

    // Same for a column the picker plotted against the row number.
    ax.clear_series();
    csv->set_x_column(id, spectra::CSV_ROW_INDEX);
    request.x_col  = spectra::CSV_ROW_INDEX;
    request.y_cols = {2};
    ASSERT_EQ(spectra::plot_csv_selection(fig, &ax, request), 1u);
    model.set_query("b");
    size_t b_row = model.rows().size();
    for (size_t i = 0; i < model.rows().size(); ++i)
    {
        if (model.rows()[i].kind == RowKind::Field && model.rows()[i].label == "b")
            b_row = i;
    }
    ASSERT_LT(b_row, model.rows().size());
    EXPECT_TRUE(model.toggle_row(b_row).ok);
    EXPECT_EQ(ax.series().size(), 1u);
    EXPECT_EQ(removed.size(), 2u);
    std::filesystem::remove(path);
}

TEST(DataSidebar, ClosingACsvFileCanBeUndone)
{
    // QA S2-15: Data panel > right-click a CSV > Close removed it at once,
    // and Ctrl+Z undid the step before it instead of bringing it back.
    const std::string path = temp_path("close_undo.csv");
    {
        std::ofstream f(path);
        f << "t,a,b\n0,1,5\n1,2,6\n";
    }
    DataSidebar          sidebar;
    BuiltinProviderHooks hooks;
    CsvProvider*         csv = install_builtin_providers(sidebar.model(), hooks);
    ASSERT_NE(csv, nullptr);
    sidebar.set_csv_provider(csv);
    spectra::UndoManager undo;
    sidebar.set_undo_manager(&undo);
    const uint64_t id = csv->open_file(path);
    ASSERT_NE(id, 0u);
    ASSERT_TRUE(csv->set_x_column(id, 1));
    sidebar.model().refresh();

    auto source_row = [&]() -> size_t
    {
        const auto& rows = sidebar.model().rows();
        for (size_t i = 0; i < rows.size(); ++i)
        {
            if (rows[i].kind == RowKind::Source)
                return i;
        }
        return rows.size();
    };
    ASSERT_LT(source_row(), sidebar.model().rows().size());
    EXPECT_FALSE(sidebar.close_source_row(0)) << "the provider row is not a source";

    ASSERT_TRUE(sidebar.close_source_row(source_row()));
    EXPECT_TRUE(csv->files().empty());
    EXPECT_EQ(sidebar.model().source_count(), 0u);
    EXPECT_NE(sidebar.model().status().find("Ctrl+Z"), std::string::npos)
        << sidebar.model().status();
    ASSERT_TRUE(undo.can_undo());
    EXPECT_EQ(undo.undo_description(), "Close spectra_data_sidebar_close_undo.csv");

    // Undo brings the same file back (same id, same x column); redo closes it.
    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(csv->files().size(), 1u);
    EXPECT_EQ(csv->files()[0].id, id);
    EXPECT_EQ(csv->file_x_column(id), 1);
    EXPECT_EQ(sidebar.model().source_count(), 1u);
    EXPECT_EQ(sidebar.model().status(), "Reopened spectra_data_sidebar_close_undo.csv");
    ASSERT_TRUE(undo.redo());
    EXPECT_TRUE(csv->files().empty());

    // Opened again meanwhile: undo does not add a second copy.
    ASSERT_NE(csv->open_file(path), 0u);
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(csv->files().size(), 1u);
    std::filesystem::remove(path);
}

// QA S1-14: a source's context menu opened with Close as its first item,
// under the pointer.  Close is now last, after a separator.
TEST(DataSidebar, CloseIsTheLastSourceMenuItemAfterASeparator)
{
    RowMenuState csv_file;
    csv_file.source_row       = true;
    csv_file.can_close        = true;
    csv_file.can_expand       = true;
    csv_file.provider_actions = true;
    csv_file.has_open         = true;
    EXPECT_EQ(row_menu_items(csv_file),
              (std::vector<RowMenuItem>{RowMenuItem::ExpandOrCollapse,
                                        RowMenuItem::Open,
                                        RowMenuItem::Separator,
                                        RowMenuItem::Close}));

    RowMenuState replaceable = csv_file;
    replaceable.can_replace  = true;
    EXPECT_EQ(row_menu_items(replaceable),
              (std::vector<RowMenuItem>{RowMenuItem::ExpandOrCollapse,
                                        RowMenuItem::Open,
                                        RowMenuItem::Replace,
                                        RowMenuItem::Separator,
                                        RowMenuItem::Close}));

    RowMenuState with_table   = replaceable;
    with_table.can_show_table = true;
    EXPECT_EQ(row_menu_items(with_table),
              (std::vector<RowMenuItem>{RowMenuItem::ExpandOrCollapse,
                                        RowMenuItem::Open,
                                        RowMenuItem::Table,
                                        RowMenuItem::Replace,
                                        RowMenuItem::Separator,
                                        RowMenuItem::Close}));
    // There is nothing to show of a file that is not read yet.
    with_table.state = DataSource::State::NotLoaded;
    EXPECT_FALSE(std::ranges::count(row_menu_items(with_table), RowMenuItem::Table));
    RowMenuState changing     = replaceable;
    changing.can_follow       = true;
    changing.can_reload       = true;
    changing.can_shift        = true;
    changing.can_add_to_plots = true;
    EXPECT_EQ(row_menu_items(changing),
              (std::vector<RowMenuItem>{RowMenuItem::ExpandOrCollapse,
                                        RowMenuItem::Open,
                                        RowMenuItem::Follow,
                                        RowMenuItem::Reload,
                                        RowMenuItem::Replace,
                                        RowMenuItem::AddToPlots,
                                        RowMenuItem::Shift,
                                        RowMenuItem::Separator,
                                        RowMenuItem::Close}));

    RowMenuState live = csv_file;
    live.state        = DataSource::State::Running;
    live.has_details  = true;
    const auto items  = row_menu_items(live);
    ASSERT_FALSE(items.empty());
    EXPECT_EQ(items.front(), RowMenuItem::Stop);
    EXPECT_EQ(items.back(), RowMenuItem::Close);

    // Only Close: no separator above it.
    RowMenuState only_close;
    only_close.source_row = true;
    only_close.can_close  = true;
    EXPECT_EQ(row_menu_items(only_close), (std::vector<RowMenuItem>{RowMenuItem::Close}));

    // A provider row has no Close.
    RowMenuState provider = csv_file;
    provider.source_row   = false;
    EXPECT_EQ(row_menu_items(provider),
              (std::vector<RowMenuItem>{RowMenuItem::ExpandOrCollapse, RowMenuItem::Open}));
}

TEST(DataSidebarProviders, TopicsGroupBySourceAndSubscribe)
{
    using spectra::ui::topics::TopicsPanel;
    TopicsPanel                                        panel;
    std::vector<spectra::ui::topics::SubscribeRequest> subs;
    std::vector<std::pair<std::string, bool>>          toggles;
    int                                                list_requests = 0;
    panel.set_list_request_callback([&]() { ++list_requests; });
    panel.set_subscribe_request_callback([&](const spectra::ui::topics::SubscribeRequest& r)
                                         { subs.push_back(r); });
    panel.set_data_source_callbacks(
        []()
        {
            return std::vector<spectra::ui::topics::DataSourceRow>{{"sine", true, false},
                                                                   {"idle", false, false}};
        },
        [&](const std::string& name, bool start) { toggles.emplace_back(name, start); });

    std::vector<spectra::ipc::TopicInfoEntry> topics(4);
    topics[0].name             = "sine/a";
    topics[0].estimated_hz     = 50.0;
    topics[0].publisher_online = true;
    topics[1].name             = "imu/accel_x";
    topics[2].name             = "imu/accel_y";
    topics[3].name             = "temperature";
    panel.set_topics(topics);

    DataSidebarModel     model;
    BuiltinProviderHooks hooks;
    hooks.topics_panel = &panel;
    install_builtin_providers(model, hooks);
    ASSERT_EQ(model.provider_count(), 2u);   // csv, topics
    model.refresh();
    EXPECT_EQ(list_requests, 1);   // the sidebar keeps the topic list fresh

    const auto& srcs = model.sources(1);
    ASSERT_EQ(srcs.size(), 3u);   // sine, idle, Topics
    EXPECT_EQ(srcs[0].name, "sine");
    EXPECT_EQ(srcs[0].state, DataSource::State::Running);
    ASSERT_EQ(srcs[0].fields.size(), 1u);
    EXPECT_EQ(srcs[0].fields[0].name, "a");
    EXPECT_EQ(srcs[0].fields[0].detail, "50 Hz");
    EXPECT_EQ(srcs[1].state, DataSource::State::Stopped);
    EXPECT_TRUE(srcs[1].fields.empty());
    EXPECT_EQ(srcs[2].name, "Topics");
    ASSERT_EQ(srcs[2].fields.size(), 3u);
    EXPECT_EQ(srcs[2].fields[0].group, "");   // "temperature" (no parent) sorts first
    EXPECT_EQ(srcs[2].fields[1].group, "imu");
    EXPECT_EQ(srcs[2].fields[1].name, "accel_x");

    // Plot subscribes the target figure / axes.
    model.set_target_provider(
        []()
        {
            PlotTarget t;
            t.figure_id  = 5;
            t.axes_index = 1;
            return t;
        });
    model.set_query("accel_y");
    ASSERT_GE(model.selected(), 0);
    EXPECT_EQ(model.drag_payload(static_cast<size_t>(model.selected())).type,
              spectra::ui::topics::TOPIC_DRAG_TYPE);
    ASSERT_TRUE(model.activate_selected().ok) << model.status();
    ASSERT_EQ(subs.size(), 1u);
    EXPECT_EQ(subs[0].topic_name, "imu/accel_y");
    EXPECT_EQ(subs[0].figure_id, 5u);
    EXPECT_EQ(subs[0].axes_index, 1u);

    // Start / stop a plugin source.
    DataProvider* prov = model.find_provider("topics");
    ASSERT_NE(prov, nullptr);
    EXPECT_TRUE(prov->set_source_running(srcs[1].key, true));
    ASSERT_EQ(toggles.size(), 1u);
    EXPECT_EQ(toggles[0], (std::pair<std::string, bool>{"idle", true}));
    EXPECT_FALSE(prov->set_source_running(12345, true));
}

TEST(DataSidebarProviders, TopicsWithoutTransportShowHint)
{
    spectra::ui::topics::TopicsPanel panel;
    TopicProvider                    prov(&panel);
    std::vector<DataSource>          out;
    prov.list_sources(out);
    EXPECT_TRUE(out.empty());
    EXPECT_NE(prov.empty_hint().find("not connected"), std::string::npos);
    EXPECT_FALSE(prov.plot_field(0, 1, {}).ok);
}

// ─── Layout ──────────────────────────────────────────────────────────────────

TEST(DataSidebarLayout, LeftPanelDocksBetweenRailAndCanvas)
{
    LayoutManager lm;
    lm.update(1280.0f, 800.0f);
    const float canvas_x = lm.canvas_rect().x;
    const float canvas_w = lm.canvas_rect().w;
    EXPECT_FLOAT_EQ(lm.left_panel_rect().w, 0.0f);

    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);
    const auto lp = lm.left_panel_rect();
    EXPECT_FLOAT_EQ(lp.x, lm.nav_rail_rect().w);
    EXPECT_FLOAT_EQ(lp.w, LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);
    EXPECT_FLOAT_EQ(lp.y, LayoutManager::COMMAND_BAR_HEIGHT);
    EXPECT_FLOAT_EQ(lm.canvas_rect().x, canvas_x + lp.w);
    EXPECT_FLOAT_EQ(lm.canvas_rect().w, canvas_w - lp.w);

    lm.set_left_panel_width(10000.0f);   // clamped
    EXPECT_FLOAT_EQ(lm.left_panel_width(), LayoutManager::LEFT_PANEL_MAX_WIDTH);
    lm.set_left_panel_width(LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);

    // At a UI scale of 200 % it is twice as wide, as the inspector is.
    lm.set_ui_scale(2.0f);
    lm.update(3000.0f, 1600.0f);
    EXPECT_FLOAT_EQ(lm.left_panel_rect().w, 2.0f * LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);
    lm.set_ui_scale(1.0f);

    // Too narrow: the panel hides instead of squeezing the canvas.
    lm.update(
        LayoutManager::NAV_RAIL_COLLAPSED_WIDTH + LayoutManager::WINDOW_MIN_CANVAS_WIDTH + 40.0f,
        600.0f);
    EXPECT_TRUE(lm.is_left_panel_auto_hidden());
    EXPECT_FLOAT_EQ(lm.left_panel_rect().w, 0.0f);
    EXPECT_GE(lm.canvas_rect().w, LayoutManager::WINDOW_MIN_CANVAS_WIDTH);

    lm.set_left_panel_visible(false);
    lm.update(1280.0f, 800.0f);
    EXPECT_FLOAT_EQ(lm.canvas_rect().x, canvas_x);
}

TEST(DataSidebarLayout, HiddenInspectorReservesNoSpace)
{
    // 700 px window: rail 72 + min canvas 160 leaves 468 px. With the inspector
    // closed all of it is available to the sidebar.
    LayoutManager lm;
    lm.set_inspector_visible(false);
    lm.set_left_panel_visible(true);
    lm.update(700.0f, 600.0f);
    EXPECT_FALSE(lm.is_left_panel_auto_hidden());
    EXPECT_FLOAT_EQ(lm.left_panel_rect().w, LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);

    // Opening the inspector takes its share first; the sidebar gets the rest
    // (or hides when that is below LEFT_PANEL_MIN_FIT_WIDTH).
    lm.set_inspector_visible(true);
    lm.update(700.0f, 600.0f);
    const float space = 700.0f - lm.nav_rail_rect().w - LayoutManager::WINDOW_MIN_CANVAS_WIDTH;
    const float left  = space - lm.inspector_fitted_width();
    EXPECT_FLOAT_EQ(lm.left_panel_rect().w,
                    left >= LayoutManager::LEFT_PANEL_MIN_FIT_WIDTH
                        ? std::min(left, LayoutManager::LEFT_PANEL_DEFAULT_WIDTH)
                        : 0.0f);
    EXPECT_LT(lm.left_panel_rect().w, LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);
}

TEST(DataSidebarProviders, ActiveFigureTargetUsesOrCreatesFigure)
{
    spectra::FigureRegistry registry;
    spectra::FigureManager  figures(registry);

    // No figure yet: one is created with a 1x1 subplot.
    PlotTarget created = active_figure_target(figures, nullptr);
    ASSERT_NE(created.axes, nullptr);
    Figure* fig = registry.get(created.figure_id);
    ASSERT_NE(fig, nullptr);
    EXPECT_EQ(created.axes, fig->axes().front().get());
    EXPECT_EQ(created.axes_index, 0u);

    // Existing figure: same axes, no new figure.
    const size_t     count = registry.count();
    const PlotTarget again = active_figure_target(figures, nullptr);
    EXPECT_EQ(again.axes, created.axes);
    EXPECT_EQ(again.figure_id, created.figure_id);
    EXPECT_EQ(registry.count(), count);
}

// Ctrl+K plots into the plot that was clicked last.
TEST(DataSidebarProviders, ActiveFigureTargetPrefersThePlotGiven)
{
    spectra::FigureRegistry registry;
    spectra::FigureManager  figures(registry);
    const PlotTarget        first = active_figure_target(figures, nullptr);
    Figure*                 fig   = registry.get(first.figure_id);
    ASSERT_NE(fig, nullptr);
    Axes& second = fig->subplot(2, 1, 2);

    const PlotTarget t = active_figure_target(figures, nullptr, &second);
    EXPECT_EQ(t.axes, &second);
    EXPECT_EQ(fig->axes().at(t.axes_index).get(), &second);   // the topics go by the index

    Figure other;
    EXPECT_EQ(active_figure_target(figures, nullptr, &other.subplot(1, 1, 1)).axes, first.axes);
}

// ─── Signals of the command palette ──────────────────────────────────────────

TEST(PaletteSignals, ListsEveryFieldWhateverTheSidebarShows)
{
    DataSidebarModel model;
    FakeProvider*    logs               = add_logs(model);
    logs->sources[0].fields[0].unit     = "rad";
    logs->sources[1].fields[0].disabled = true;
    model.refresh();
    model.set_query("lat");

    const auto signals = list_palette_signals(model);
    ASSERT_EQ(signals.size(), 5u);
    EXPECT_EQ(signals[0].name, "attitude/roll");
    EXPECT_EQ(signals[0].source, "flight.ulg");
    EXPECT_EQ(signals[0].unit, "rad");
    EXPECT_TRUE(signals[0].disabled.empty());
    EXPECT_FALSE(signals[0].plotted);
    EXPECT_EQ(signals[4].name, "alt");
    EXPECT_EQ(signals[4].disabled, "not numeric");
}

TEST(PaletteSignals, PlotsIntoTheTargetOrANewSubplot)
{
    DataSidebarModel model;
    FakeProvider*    logs = add_logs(model);
    model.refresh();
    const auto signals = list_palette_signals(model);
    Figure     fig;
    Axes&      active = fig.subplot(2, 1, 1);
    Axes&      made   = fig.subplot(2, 1, 2);
    const auto target = [&]()
    {
        PlotTarget t;
        t.axes = &active;
        return t;
    };

    EXPECT_TRUE(
        plot_palette_signal(model, signals[1], spectra::PaletteSignalPlace::ActivePlot, target).ok);
    ASSERT_EQ(logs->plotted.size(), 1u);
    EXPECT_EQ(logs->plotted[0], (std::pair<uint64_t, uint64_t>{7, 1}));
    EXPECT_EQ(logs->last_target.axes, &active);

    model.set_placer(
        [&](DataSidebarModel::PlotPlace place, const DataSidebarModel::PlotFn& plot)
        {
            EXPECT_EQ(place, DataSidebarModel::PlotPlace::NewSubplot);
            PlotTarget t;
            t.axes = &made;
            return plot(t);
        });
    const auto unused = []() -> PlotTarget
    {
        ADD_FAILURE() << "asked for the active plot";
        return {};
    };
    EXPECT_TRUE(
        plot_palette_signal(model, signals[1], spectra::PaletteSignalPlace::NewSubplot, unused).ok);
    EXPECT_EQ(logs->last_target.axes, &made);
}

// ─── Drawing ─────────────────────────────────────────────────────────────────

TEST(DataSidebar, DrawsWithImGui)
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

    LayoutManager lm;
    DataSidebar   sidebar;
    sidebar.set_layout_manager(&lm);
    add_logs(sidebar.model());
    sidebar.model().add_provider(std::make_unique<FakeProvider>("empty", "Nothing"));

    // Hidden: draw is a no-op and does not list sources.
    ImGui::NewFrame();
    sidebar.draw();
    ImGui::Render();
    EXPECT_TRUE(sidebar.model().rows().empty());

    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);
    for (const char* query : {"", "gps", "no-such-field"})
    {
        sidebar.model().set_query(query);
        ImGui::NewFrame();
        sidebar.draw();
        ImGui::Render();
    }
    EXPECT_EQ(sidebar.model().source_count(), 2u);
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}

// The mouse and the keys select several fields, and the keyboard plots them.
TEST(DataSidebar, ClicksWithCtrlAndShiftSelectSeveralFields)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io              = ImGui::GetIO();
    io.DisplaySize           = ImVec2(1280.0f, 800.0f);
    io.DeltaTime             = 1.0f / 60.0f;
    io.ConfigMacOSXBehaviors = false;   // Ctrl stays Ctrl
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);

    LayoutManager lm;
    DataSidebar   sidebar;
    sidebar.set_layout_manager(&lm);
    auto&         model = sidebar.model();
    FakeProvider* logs  = add_logs(model);
    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);
    const auto frame = [&]
    {
        ImGui::NewFrame();
        sidebar.draw();
        ImGui::Render();
    };
    frame();
    model.set_expanded("p:logs/s:7/g:attitude", true);
    model.set_expanded("p:logs/s:7/g:gps", true);
    frame();
    frame();
    // The rows are in the child window of the tree, all of one height.
    const ImGuiWindow* tree = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (std::string(w->Name).find("##data_tree") != std::string::npos)
            tree = w;
    ASSERT_NE(tree, nullptr);
    const float row_h = (tree->DC.CursorMaxPos.y - tree->DC.CursorStartPos.y)
                        / static_cast<float>(model.rows().size());
    const auto click = [&](const std::string& label, ImGuiKey mod = ImGuiKey_None, int times = 1)
    {
        const float y = tree->DC.CursorStartPos.y
                        + (static_cast<float>(row_named(model, label)) + 0.5f) * row_h;
        io.AddMousePosEvent(tree->Pos.x + 120.0f, y);
        if (mod != ImGuiKey_None)
            io.AddKeyEvent(mod, true);
        frame();
        for (int i = 0; i < times; ++i)
        {
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
        }
        if (mod != ImGuiKey_None)
            io.AddKeyEvent(mod, false);
        // So that the next click is no double click.
        io.DeltaTime = 1.0f;
        frame();
        io.DeltaTime = 1.0f / 60.0f;
    };
    const auto press = [&](ImGuiKey key, ImGuiKey mod = ImGuiKey_None)
    {
        if (mod != ImGuiKey_None)
            io.AddKeyEvent(mod, true);
        io.AddKeyEvent(key, true);
        frame();
        io.AddKeyEvent(key, false);
        if (mod != ImGuiKey_None)
            io.AddKeyEvent(mod, false);
        frame();
    };

    click("roll");
    EXPECT_EQ(selected_labels(model), Labels{"roll"});
    click("lon", ImGuiMod_Ctrl);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "lon"}));
    click("lat", ImGuiMod_Shift);
    EXPECT_EQ(selected_labels(model), (Labels{"lat", "lon"}));
    EXPECT_TRUE(logs->plotted.empty());
    // A quick second click with Ctrl is no double click that plots.
    click("roll", ImGuiMod_Ctrl, 2);
    EXPECT_TRUE(logs->plotted.empty());

    click("roll");
    press(ImGuiKey_DownArrow, ImGuiMod_Shift);
    press(ImGuiKey_DownArrow, ImGuiMod_Shift);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch", "lat"}));
    spectra::ui::list_had_keys() = true;   // Escape closes the menu of the rows
    press(ImGuiKey_Escape);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch", "lat"}));
    spectra::ui::list_had_keys() = false;
    press(ImGuiKey_Escape);
    EXPECT_EQ(selected_labels(model), Labels{"lat"});
    press(ImGuiKey_A, ImGuiMod_Ctrl);
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch", "lat", "lon"}));
    press(ImGuiKey_Enter);
    EXPECT_EQ(logs->plotted.size(), 4u);

    // A double click plots its row only, with the others selected or not.
    click("gps", ImGuiMod_Ctrl);   // folds, and leaves the selection
    EXPECT_EQ(selected_labels(model), (Labels{"roll", "pitch"}));
    logs->plotted.clear();
    click("pitch", ImGuiKey_None, 2);
    ASSERT_EQ(logs->plotted.size(), 1u);
    EXPECT_EQ(logs->plotted[0], (std::pair<uint64_t, uint64_t>{7, 1}));

    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}

// The left button drags two fields to a plot over the time, the right one x and y.
TEST(DataSidebar, TheRightButtonDragsOneFieldOverTheOther)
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

    LayoutManager lm;
    DataSidebar   sidebar;
    sidebar.set_layout_manager(&lm);
    auto&         model = sidebar.model();
    FakeProvider* logs  = add_logs(model);
    logs->xy            = true;
    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);
    int         drops = 0;
    std::string text;
    const auto  frame = [&]
    {
        ImGui::NewFrame();
        // Before the panel: Dear ImGui drops at once then when it knows no button.
        ImGui::SetNextWindowPos(ImVec2(700.0f, 100.0f));
        ImGui::SetNextWindowSize(ImVec2(400.0f, 400.0f));
        ImGui::Begin("plot");
        ImGui::InvisibleButton("##plot", ImVec2(380.0f, 350.0f));
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(XY_FIELDS_DRAG_TYPE))
            {
                XyFields xy;
                ASSERT_EQ(p->DataSize, static_cast<int>(sizeof(xy)));
                std::memcpy(&xy, p->Data, sizeof(xy));
                model.plot_xy(xy, {});
                ++drops;
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::End();
        ImGui::LogToBuffer();
        sidebar.draw();
        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
    };
    frame();
    model.set_expanded("p:logs/s:7/g:gps", true);
    frame();
    frame();
    const ImGuiWindow* tree = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (std::string(w->Name).find("##data_tree") != std::string::npos)
            tree = w;
    ASSERT_NE(tree, nullptr);
    const float row_h = (tree->DC.CursorMaxPos.y - tree->DC.CursorStartPos.y)
                        / static_cast<float>(model.rows().size());
    const auto over = [&](const std::string& label)
    {
        return ImVec2(tree->Pos.x + 120.0f,
                      tree->DC.CursorStartPos.y
                          + (static_cast<float>(row_named(model, label)) + 0.5f) * row_h);
    };
    const auto move = [&](ImVec2 to)
    {
        io.AddMousePosEvent(to.x, to.y);
        frame();
        frame();
    };
    const auto button = [&](int which, bool down)
    {
        io.AddMouseButtonEvent(which, down);
        frame();
    };
    const auto any_popup = [] {
        return ImGui::IsPopupOpen(nullptr,
                                  ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    };
    const ImVec2 plot(850.0f, 300.0f);

    model.select(row_named(model, "lon"));
    model.toggle_field(row_named(model, "lat"));
    move(over("lon"));
    button(1, true);
    EXPECT_EQ(ImGui::GetDragDropPayload(), nullptr) << "a click opens the menu";
    move(plot);
    ASSERT_NE(ImGui::GetDragDropPayload(), nullptr);
    EXPECT_NE(text.find("lat vs lon"), std::string::npos) << text;
    for (int i = 0; i < 5; ++i)
        frame();
    EXPECT_EQ(drops, 0) << "the button is still down";
    button(1, false);
    frame();
    EXPECT_EQ(drops, 1);
    ASSERT_EQ(logs->xys.size(), 1u);
    EXPECT_EQ(logs->xys[0], (std::pair<uint64_t, uint64_t>{3, 2})) << "x is lon, selected first";
    EXPECT_EQ(ImGui::GetDragDropPayload(), nullptr);
    EXPECT_FALSE(any_popup());

    // Back on the list nothing happens, and no menu opens.
    move(over("lon"));
    button(1, true);
    move(plot);
    move(over("lon"));
    button(1, false);
    frame();
    EXPECT_EQ(drops, 1);
    EXPECT_FALSE(any_popup());

    // A click is the menu, as ever.
    button(1, true);
    button(1, false);
    frame();
    EXPECT_TRUE(any_popup());
    EXPECT_NE(text.find("Plot lat vs lon"), std::string::npos) << text;
    EXPECT_NE(text.find("Plot lon vs lat"), std::string::npos) << text;
    ImGui::ClosePopupsOverWindow(nullptr, false);
    frame();

    // A row that is not selected, or a source that cannot: no such drag.
    move(over("flight.ulg"));
    button(1, true);
    move(plot);
    EXPECT_EQ(ImGui::GetDragDropPayload(), nullptr);
    button(1, false);
    logs->xy = false;
    move(over("lon"));
    button(1, true);
    move(plot);
    EXPECT_EQ(ImGui::GetDragDropPayload(), nullptr);
    button(1, false);
    EXPECT_EQ(drops, 1);

    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}

// Dear ImGui draws letters from left to right: a Hebrew name is turned round for it.
TEST(DataSidebar, TheNameUnderADragReadsFromTheRight)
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

    LayoutManager lm;
    DataSidebar   sidebar;
    sidebar.set_layout_manager(&lm);
    auto&      model = sidebar.model();
    auto       logs  = std::make_unique<FakeProvider>("logs", "Log files");
    DataSource s;
    s.name   = "flight.ulg";
    s.key    = 7;
    s.fields = {field("", "מתח", 0)};
    logs->sources.push_back(s);
    model.add_provider(std::move(logs));
    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);
    std::string text;
    const auto  frame = [&]
    {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        sidebar.draw();
        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
    };
    frame();
    model.set_expanded("p:logs/s:7", true);
    frame();
    frame();
    const ImGuiWindow* tree = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (std::string(w->Name).find("##data_tree") != std::string::npos)
            tree = w;
    ASSERT_NE(tree, nullptr);
    const float row_h = (tree->DC.CursorMaxPos.y - tree->DC.CursorStartPos.y)
                        / static_cast<float>(model.rows().size());
    const float y =
        tree->DC.CursorStartPos.y + (static_cast<float>(row_named(model, "מתח")) + 0.5f) * row_h;
    io.AddMousePosEvent(tree->Pos.x + 120.0f, y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(tree->Pos.x + 160.0f, y);
    frame();
    frame();
    ASSERT_NE(ImGui::GetDragDropPayload(), nullptr);
    EXPECT_NE(text.find("חתמ"), std::string::npos) << text;
    EXPECT_EQ(text.find("מתח"), std::string::npos) << text;

    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}

// QA S2-17: "Plotted temp_c (50000 rows)" stayed under the field count for the
// whole session.  The status is now a notice that fades after a few seconds
// (its row stays reserved, so the tree does not move).
TEST(DataSidebar, StatusMessageFadesOut)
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

    LayoutManager lm;
    DataSidebar   sidebar;
    sidebar.set_layout_manager(&lm);
    add_logs(sidebar.model());
    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);

    // Vertices the sidebar window drew this frame (text adds a quad per glyph).
    auto frame = [&](float dt)
    {
        io.DeltaTime = dt;
        ImGui::NewFrame();
        sidebar.draw();
        ImGui::Render();
        ImGuiWindow* w = ImGui::FindWindowByName("##data_sidebar");
        return w ? w->DrawList->VtxBuffer.Size : 0;
    };
    frame(1.0f / 60.0f);
    const int quiet = frame(1.0f / 60.0f);
    sidebar.model().set_status("Plotted temp_c (50000 rows)", false);
    const int shown = frame(1.0f / 60.0f);
    // About four vertices per glyph; other content (a caret) may differ by a
    // quad between frames.
    constexpr int TEXT = 40;
    EXPECT_GT(shown, quiet + TEXT) << "the new status is drawn";
    EXPECT_GT(frame(1.0f), quiet + TEXT) << "still shown a second later";
    frame(10.0f);
    EXPECT_LT(frame(1.0f / 60.0f), quiet + TEXT) << "gone after the hold and fade";
    sidebar.model().set_status("Plotted battery_v (50000 rows)", false);
    EXPECT_GT(frame(1.0f / 60.0f), quiet + TEXT) << "a new message shows again";

    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}

// Replace File... of a CSV file: the new one is in its place, plotted against the
// same column, until undo.
TEST(DataSidebar, AReplacedFileIsListedInPlaceOfTheOldOne)
{
    const auto write = [](const char* name, const char* text)
    {
        const std::string path = temp_path(name);
        std::ofstream(path) << text;
        return path;
    };
    const std::string one = write("replace_1.csv", "t,a,b\n0,1,5\n1,2,6\n");
    const std::string two = write("replace_2.csv", "b,t,a\n7,0,1\n8,1,2\n9,2,3\n");

    DataSidebar              sidebar;
    std::vector<std::string> asked;
    BuiltinProviderHooks     hooks;
    hooks.replace_csv_file = [&](const std::string& path) { asked.push_back(path); };
    CsvProvider* csv       = install_builtin_providers(sidebar.model(), hooks);
    sidebar.set_csv_provider(csv);
    spectra::UndoManager undo;
    sidebar.set_undo_manager(&undo);
    const uint64_t id = csv->open_file(one);
    ASSERT_TRUE(csv->set_x_column(id, 2));

    ASSERT_TRUE(csv->supports_replace());
    csv->replace_source(id);
    EXPECT_EQ(asked, std::vector<std::string>{one});

    const auto data = std::make_shared<const spectra::CsvData>(spectra::parse_csv(two));
    sidebar.replace_csv_file(one, two, data, false);
    ASSERT_EQ(csv->files().size(), 1u);
    EXPECT_EQ(csv->files()[0].path, two);
    EXPECT_EQ(csv->files()[0].x_col, 0) << "b, which is the first column now";
    EXPECT_EQ(sidebar.model().source_count(), 1u);

    ASSERT_TRUE(undo.undo());
    ASSERT_EQ(csv->files().size(), 1u);
    EXPECT_EQ(csv->files()[0].path, one);
    EXPECT_EQ(csv->files()[0].x_col, 2);
    ASSERT_TRUE(undo.redo());
    ASSERT_EQ(csv->files().size(), 1u);
    EXPECT_EQ(csv->files()[0].path, two);
    ASSERT_TRUE(undo.undo());

    // Some curves still show the old one.
    sidebar.replace_csv_file(one, two, data, true);
    EXPECT_EQ(csv->files().size(), 2u);
    std::filesystem::remove(one);
    std::filesystem::remove(two);
}

// "Follow" and "Reload" of a file in its menu.
TEST(DataSidebar, ACsvFileCanBeFollowedOrReadAgain)
{
    const std::string path = temp_path("follow_menu.csv");
    std::ofstream(path) << "t,a\n0,1\n";
    bool                     available = false;
    bool                     followed  = false;
    std::vector<std::string> reloaded;
    BuiltinProviderHooks     hooks;
    hooks.reload_csv_file = [&](const std::string& p) { reloaded.push_back(p); };
    hooks.follow_csv_file = {.available   = [&] { return available; },
                             .is_followed = [&](const std::string&) { return followed; },
                             .follow      = [&](const std::string&, bool on) { followed = on; }};
    DataSidebar    sidebar;
    CsvProvider*   csv = install_builtin_providers(sidebar.model(), hooks);
    const uint64_t id  = csv->open_file(path);
    ASSERT_NE(id, 0u);
    const auto listed = [&]
    {
        std::vector<DataSource> sources;
        csv->list_sources(sources);
        return sources.at(0);
    };
    EXPECT_FALSE(csv->supports_follow(id)) << "not in every window";
    available = true;
    EXPECT_TRUE(csv->supports_follow(id));
    EXPECT_TRUE(csv->supports_reload(id));
    csv->reload_source(id);
    EXPECT_EQ(reloaded, std::vector<std::string>{path});

    std::ofstream(path, std::ios::app) << "1,2\n";
    EXPECT_NE(listed().warning, "");
    csv->follow_source(id, true);
    EXPECT_TRUE(followed);
    EXPECT_FALSE(csv->supports_reload(id)) << "it is always read again";
    EXPECT_EQ(listed().detail, "1 row, following");
    EXPECT_TRUE(listed().tooltip.ends_with(", following"));
    EXPECT_EQ(listed().warning, "");
    csv->follow_source(id, false);
    EXPECT_FALSE(followed);

    // Rows can only be added to text; other files can be read again.
    spectra::CsvData sheet = spectra::parse_csv_text("t,a\n0,1\n");
    sheet.source           = spectra::CsvSource::Sheet;
    const uint64_t book    = csv->add_file(temp_path("follow_menu.xlsx"), std::move(sheet));
    ASSERT_NE(book, 0u);
    EXPECT_FALSE(csv->supports_follow(book));
    EXPECT_TRUE(csv->supports_reload(book));
    csv->remove_file(book);

    // One that is listed without having been read.
    sidebar.set_csv_provider(csv);
    sidebar.add_unloaded_files({temp_path("follow_unread.csv")});
    std::vector<DataSource> sources;
    csv->list_sources(sources);
    ASSERT_EQ(sources.size(), 2u);
    EXPECT_FALSE(csv->supports_follow(sources[1].key));
    EXPECT_FALSE(csv->supports_reload(sources[1].key));
    std::filesystem::remove(path);
}

// The rows of a followed file, for what is plotted from the panel from now on.
TEST(DataSidebar, AFollowedFileHasItsNewRows)
{
    const std::string path  = temp_path("follow_rows.csv");
    const auto        parse = [&](const std::string& text)
    {
        std::ofstream(path) << text;
        return std::make_shared<spectra::CsvData>(spectra::parse_csv(path));
    };
    CsvProvider    csv;
    const uint64_t id   = csv.add_file(path, parse("t,a,b\n0,1,5\n"));
    const auto     file = [&]() -> const CsvProvider::File& { return csv.files().at(0); };
    ASSERT_TRUE(csv.set_x_column(id, 2));
    const auto all = parse("t,a,b\n0,1,5\n1,2,6\n");
    csv.take_rows(path, all, nullptr, {});
    EXPECT_EQ(file().data, all);
    EXPECT_EQ(file().id, id);
    EXPECT_EQ(file().x_col, 2);
    EXPECT_FALSE(file().outdated);

    // Written again, with its columns elsewhere.
    csv.take_rows(path, parse("b,a\n5,1\n"), nullptr, {});
    EXPECT_EQ(file().x_col, 0);

    // Of another file, and read another way.
    csv.take_rows(temp_path("follow_other.csv"), all, nullptr, {});
    EXPECT_EQ(file().data->num_rows, 1u);
    EXPECT_EQ(file().data->headers, (std::vector<std::string>{"b", "a"}));
    std::filesystem::remove(path);
}

// With an x formula of its own, or dates that the user read the other way, the file has
// a table of its own.
TEST(DataSidebar, AFollowedFileKeepsItsXFormulaAndDateOrder)
{
    const std::string path  = temp_path("follow_formula.csv");
    const auto        parse = [&](const std::string& text)
    {
        std::ofstream(path) << text;
        return std::make_shared<spectra::CsvData>(spectra::parse_csv(path));
    };
    const std::string head = "ms,day,a\n";
    const std::string one  = "0,01/02/2026,1\n1000,02/02/2026,2\n";
    const std::string two  = "2000,03/02/2026,3\n3000,04/02/2026,4\n";
    const auto        read = [](spectra::CsvData data)
    {
        const auto other = data.date_order(1) == spectra::CsvDateOrder::DayFirst
                               ? spectra::CsvDateOrder::MonthFirst
                               : spectra::CsvDateOrder::DayFirst;
        return std::make_shared<spectra::CsvData>(
            spectra::csv_with_x_formula(spectra::csv_with_date_order(std::move(data), 1, other),
                                        "ms / 1000",
                                        "time (s)"));
    };
    const auto  first = parse(head + one);
    CsvProvider csv;
    csv.add_file(path, read(*first));
    const auto both = parse(head + one + two);
    const auto want = read(*both);
    const auto now  = [&]() -> const spectra::CsvData& { return *csv.files().at(0).data; };
    csv.take_rows(path, first, nullptr, {});
    ASSERT_EQ(now().columns, read(*first)->columns);
    const auto more = parse(head + two);
    csv.take_rows(path, both, more.get(), {});
    EXPECT_EQ(now().headers, want->headers);
    EXPECT_EQ(now().columns, want->columns);
    EXPECT_EQ(now().num_rows, 4u);
    EXPECT_EQ(now().date_order(1), want->date_order(1));
    // The oldest rows are let go.
    auto cut = std::make_shared<spectra::CsvData>(*both);
    spectra::csv_drop_rows(*cut, 3);
    csv.take_rows(path, cut, parse(head).get(), {});
    EXPECT_EQ(now().num_rows, 1u);
    EXPECT_EQ(now().rows_before, 3u);
    EXPECT_EQ(now().columns.back(), std::vector<double>{3.0});
    std::filesystem::remove(path);
}

// The next run in the file has not reached the state that x asks for.
TEST(DataSidebar, AFollowedFileKeepsAnXFormulaWithAWord)
{
    const auto parse = [](const std::string& text)
    { return std::make_shared<spectra::CsvData>(spectra::parse_csv_text(text)); };
    const std::string path    = temp_path("follow_word.csv");
    const std::string formula = "state == \"STABLE\" ? t : nan";
    CsvProvider       csv;
    csv.add_file(
        path,
        std::make_shared<spectra::CsvData>(
            spectra::csv_with_x_formula(*parse("t,state\n0,RAMP\n1,STABLE\n"), formula, "")));
    csv.take_rows(path, parse("t,state\n5,RAMP\n"), nullptr, {});
    ASSERT_EQ(csv.files().at(0).data->num_cols, 3u);
    const auto more = parse("t,state\n5,RAMP\n6,STABLE\n");
    auto       row  = *more;
    spectra::csv_drop_rows(row, 1);
    csv.take_rows(path, more, &row, {});
    const auto& x = csv.files().at(0).data->columns.at(2);
    ASSERT_EQ(x.size(), 2u);
    EXPECT_TRUE(std::isnan(x[0]));
    EXPECT_EQ(x[1], 6.0);
}

// The files of an opened workspace or layout are listed without being read.
TEST(DataSidebar, AFileThatIsNotLoadedCanBeReplaced)
{
    const std::string two = temp_path("replace_unread.csv");
    std::ofstream(two) << "t,a\n0,1\n";
    const std::string        one = temp_path("replace_gone.csv");
    DataSidebar              sidebar;
    std::vector<std::string> asked;
    BuiltinProviderHooks     hooks;
    hooks.replace_csv_file = [&](const std::string& path) { asked.push_back(path); };
    CsvProvider* csv       = install_builtin_providers(sidebar.model(), hooks);
    sidebar.set_csv_provider(csv);
    spectra::UndoManager undo;
    sidebar.set_undo_manager(&undo);
    sidebar.add_unloaded_files({one});
    sidebar.model().refresh();
    ASSERT_EQ(sidebar.model().sources(0).size(), 1u);
    csv->replace_source(sidebar.model().sources(0)[0].key);
    EXPECT_EQ(asked, std::vector<std::string>{one});

    sidebar.replace_csv_file(one,
                             two,
                             std::make_shared<const spectra::CsvData>(spectra::parse_csv(two)),
                             false);
    EXPECT_EQ(sidebar.files(), std::vector<std::string>{two});
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(sidebar.files(), std::vector<std::string>{one});
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(sidebar.files(), std::vector<std::string>{two});
    std::filesystem::remove(two);
}

// With the mouse: right-click on the file, then on the menu item.
TEST(DataSidebar, TheMenuOfACsvFileAsksForItsReplacement)
{
    const std::string path = temp_path("replace_menu.csv");
    std::ofstream(path) << "t,a\n0,1\n1,2\n";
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

    LayoutManager            lm;
    DataSidebar              sidebar;
    std::vector<std::string> asked;
    BuiltinProviderHooks     hooks;
    hooks.replace_csv_file = [&](const std::string& file) { asked.push_back(file); };
    CsvProvider* csv       = install_builtin_providers(sidebar.model(), hooks);
    sidebar.set_layout_manager(&lm);
    sidebar.set_csv_provider(csv);
    ASSERT_NE(csv->open_file(path), 0u);
    lm.set_left_panel_visible(true);
    lm.update(1280.0f, 800.0f);

    const auto frame = [&]
    {
        ImGui::NewFrame();
        sidebar.draw();
        ImGui::Render();
    };
    const auto click = [&](ImVec2 at, int button)
    {
        io.AddMousePosEvent(at.x, at.y);
        frame();
        io.AddMouseButtonEvent(button, true);
        frame();
        io.AddMouseButtonEvent(button, false);
        frame();
        frame();
    };
    frame();
    frame();
    const auto panel = lm.left_panel_rect();
    // The items above Close, from the top; rows from the top until one has the menu.
    for (float y = panel.y + 20.0f; y < panel.y + 300.0f && asked.empty(); y += 8.0f)
        for (int item = 0; item < 3 && asked.empty(); ++item)
        {
            click(ImVec2(panel.x + panel.w * 0.5f, y), 1);
            const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
            if (popups.empty() || !popups.back().Window)
                break;
            // The right-click selected its row.
            const auto selected = static_cast<size_t>(sidebar.model().selected());
            if (sidebar.model().rows().at(selected).kind != RowKind::Source)
                break;
            const ImGuiWindow* menu = popups.back().Window;
            const float        top  = menu->Pos.y + menu->WindowPadding.y;
            click(ImVec2(menu->Pos.x + 30.0f,
                         top
                             + (static_cast<float>(item) + 0.5f)
                                   * ImGui::GetTextLineHeightWithSpacing()),
                  0);
        }
    EXPECT_EQ(asked, std::vector<std::string>{path});
    EXPECT_EQ(csv->files().size(), 1u);
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
    std::filesystem::remove(path);
}
