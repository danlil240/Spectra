// Pure helpers behind the spectra-ros plot panel and topic monitor: plot slot layout, loading
// state, Y auto-fit rule, topic table columns and header-stamp latency.  No ROS runtime needed.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "adapters/ros2/plot_loading_state.hpp"
#include "adapters/ros2/plot_slot_layout.hpp"
#include "adapters/ros2/plot_y_autofit_rule.hpp"
#include "adapters/ros2/ui/topic_header_stamp.hpp"
#include "adapters/ros2/ui/topic_table_columns.hpp"
#include "core/layout.hpp"

using namespace spectra::adapters::ros2;

// ---------------------------------------------------------------------------
// Plot slot layout: the figure's rows are the ImGui slots
// ---------------------------------------------------------------------------

namespace
{

// The figure grid the layout code builds from the style values (constrained layout off).
std::vector<spectra::Rect> figure_rows(const PlotGridInputs& in,
                                       const PlotGridStyle&  st,
                                       float                 width)
{
    spectra::GridSpacing sp;
    sp.outer.top    = st.margin_top * in.scale;
    sp.outer.bottom = st.margin_bottom * in.scale;
    sp.outer.left   = 50.0f;
    sp.outer.right  = 10.0f;
    sp.row_gaps.assign(static_cast<size_t>(in.rows - 1), st.vgap * in.scale);
    return spectra::compute_grid_layout(width, in.canvas_h, in.rows, 1, sp, 0.0f, 0.0f, 0.0f);
}

}   // namespace

TEST(PlotSlotLayout, AxesStartBelowTheHeaderOfTheirOwnSlot)
{
    PlotGridInputs in;
    in.rows          = 3;
    in.header_h      = 62.0f;   // title row plus two series rows
    in.pitch         = 300.0f;
    in.canvas_h      = 3 * 300.0f - 9.0f;   // no separator after the last slot
    const auto rects = figure_rows(in, plot_grid_style(in), 800.0f);
    ASSERT_EQ(rects.size(), 3u);
    for (int r = 0; r < 3; ++r)
    {
        const float slot_top = static_cast<float>(r) * in.pitch;
        EXPECT_NEAR(rects[static_cast<size_t>(r)].y, slot_top + in.header_h + kPlotHeaderGap, 0.01f)
            << "row " << r;
    }
}

TEST(PlotSlotLayout, RowsShareHeightAndWidthAndFitTheirSlot)
{
    PlotGridInputs in;
    in.rows          = 4;
    in.header_h      = 44.0f;
    in.pitch         = 250.0f;
    in.canvas_h      = 4 * 250.0f - 9.0f;
    const auto rects = figure_rows(in, plot_grid_style(in), 900.0f);
    ASSERT_EQ(rects.size(), 4u);
    for (size_t r = 1; r < rects.size(); ++r)
    {
        EXPECT_FLOAT_EQ(rects[r].h, rects[0].h);
        EXPECT_FLOAT_EQ(rects[r].w, rects[0].w);
        EXPECT_FLOAT_EQ(rects[r].x, rects[0].x);
    }
    // The plot, with the room under it for tick labels, ends inside the slot.
    EXPECT_NEAR(rects[0].h, in.pitch - in.header_h - kPlotHeaderGap - kPlotAxisLabelH, 0.01f);
    const float last_bottom = rects[3].y + rects[3].h;
    EXPECT_LE(last_bottom + kPlotAxisLabelH, in.canvas_h + 9.0f + 0.01f);
}

TEST(PlotSlotLayout, SingleSlotUsesTheWholeCanvas)
{
    PlotGridInputs in;
    in.rows          = 1;
    in.header_h      = 0.0f;
    in.canvas_h      = 400.0f;
    const auto rects = figure_rows(in, plot_grid_style(in), 600.0f);
    ASSERT_EQ(rects.size(), 1u);
    EXPECT_NEAR(rects[0].y, kPlotMinTopMargin, 0.01f);
    EXPECT_NEAR(rects[0].y + rects[0].h + kPlotAxisLabelH, 400.0f, 0.01f);
}

TEST(PlotSlotLayout, UiScaleIsDividedOutOfTheStyle)
{
    PlotGridInputs a;
    a.rows                 = 2;
    a.header_h             = 40.0f;
    a.pitch                = 260.0f;
    a.canvas_h             = 2 * 260.0f - 9.0f;
    PlotGridInputs b       = a;
    b.scale                = 1.5f;
    const PlotGridStyle sa = plot_grid_style(a);
    const PlotGridStyle sb = plot_grid_style(b);
    EXPECT_NEAR(sb.margin_top * 1.5f, sa.margin_top, 0.01f);
    EXPECT_NEAR(sb.vgap * 1.5f, sa.vgap, 0.01f);
    // Laid out with the scale applied, the rows land where they do at scale 1.
    const auto ra = figure_rows(a, sa, 800.0f);
    const auto rb = figure_rows(b, sb, 800.0f);
    EXPECT_NEAR(ra[1].y, rb[1].y, 0.01f);
    EXPECT_NEAR(ra[1].h, rb[1].h, 0.01f);
}

TEST(PlotSlotLayout, CanvasInsetIsTakenOutOfTheTopMargin)
{
    // The figure's content rect starts `inset` below the canvas top; the rows must still land
    // below their headers, measured from the canvas top.
    PlotGridInputs in;
    in.rows                = 3;
    in.header_h            = 62.0f;
    in.pitch               = 300.0f;
    in.canvas_h            = 3 * 300.0f - 9.0f;
    in.canvas_inset_top    = 26.0f;
    const PlotGridStyle st = plot_grid_style(in);

    spectra::GridSpacing sp;
    sp.outer.top    = st.margin_top;
    sp.outer.bottom = st.margin_bottom;
    sp.row_gaps.assign(2, st.vgap);
    const auto rects = spectra::compute_grid_layout(800.0f,
                                                    in.canvas_h - in.canvas_inset_top,
                                                    3,
                                                    1,
                                                    sp,
                                                    0.0f,
                                                    in.canvas_inset_top,
                                                    0.0f);
    ASSERT_EQ(rects.size(), 3u);
    for (int r = 0; r < 3; ++r)
        EXPECT_NEAR(rects[static_cast<size_t>(r)].y,
                    static_cast<float>(r) * in.pitch + in.header_h + kPlotHeaderGap,
                    0.01f)
            << "row " << r;
}

TEST(PlotSlotLayout, MinimumSlotHeightCoversHeaderPlotAndAxisLabels)
{
    const float h = plot_slot_min_height(60.0f);
    EXPECT_GE(h, 60.0f + kPlotMinAxesH + kPlotAxisLabelH);
    // Taller headers need taller slots.
    EXPECT_GT(plot_slot_min_height(90.0f), plot_slot_min_height(60.0f));
}

TEST(PlotSlotLayout, HeaderPaddingBringsShortHeadersToTheTallest)
{
    EXPECT_FLOAT_EQ(plot_header_padding(30.0f, 62.0f), 32.0f);
    EXPECT_FLOAT_EQ(plot_header_padding(62.0f, 62.0f), 0.0f);
    EXPECT_FLOAT_EQ(plot_header_padding(70.0f, 62.0f), 0.0f);
}

// ---------------------------------------------------------------------------
// Loading state of the empty Plot Area
// ---------------------------------------------------------------------------

TEST(PlotLoadingState, PendingFieldsShowLoadingNotPickFields)
{
    EXPECT_EQ(plot_empty_kind(true, false, true, 0), PlotEmptyKind::Loading);
    EXPECT_EQ(plot_empty_kind(true, false, false, 2), PlotEmptyKind::Loading);
    EXPECT_EQ(plot_empty_kind(false, false, false, 1), PlotEmptyKind::Loading);
}

TEST(PlotLoadingState, IdleStatesKeepTheirHints)
{
    EXPECT_EQ(plot_empty_kind(true, false, false, 0), PlotEmptyKind::PickFields);
    EXPECT_EQ(plot_empty_kind(false, false, false, 0), PlotEmptyKind::DropHint);
    EXPECT_EQ(plot_empty_kind(true, true, true, 3), PlotEmptyKind::DropHint);
}

TEST(PlotLoadingState, TextNamesTopicsAndPercent)
{
    EXPECT_EQ(plot_loading_text({"/imu"}, 0.456), "Loading /imu ... 46%");
    EXPECT_EQ(plot_loading_text({"/imu", "/odom"}, 1.0), "Loading /imu, /odom ... 100%");
    EXPECT_EQ(plot_loading_text({"/a", "/b", "/c"}, 0.0), "Loading /a, /b +1 more ... 0%");
}

TEST(PlotLoadingState, UnknownFractionHasNoPercent)
{
    EXPECT_EQ(plot_loading_text({"/imu"}, -1.0), "Loading /imu ...");
    EXPECT_EQ(plot_loading_text({}, std::nan("")), "Loading ...");
}

// ---------------------------------------------------------------------------
// Y auto-fit after a gesture
// ---------------------------------------------------------------------------

TEST(PlotYAutofitRule, PanAlongTimeKeepsAutofit)
{
    // The pointer stays level (a few pixels of jitter) while the Y range drifts.
    EXPECT_FALSE(pointer_moved_in_y(300.0f, 303.0f));
    EXPECT_FALSE(gesture_holds_manual_y(true, true, pointer_moved_in_y(300.0f, 303.0f)));
}

TEST(PlotYAutofitRule, PanThatTravelsVerticallyTakesOverY)
{
    EXPECT_TRUE(pointer_moved_in_y(300.0f, 340.0f));
    EXPECT_TRUE(gesture_holds_manual_y(true, true, pointer_moved_in_y(300.0f, 340.0f)));
}

TEST(PlotYAutofitRule, ExplicitYDragAlwaysCountsWhenTheRangeChanged)
{
    EXPECT_TRUE(gesture_holds_manual_y(false, true, false));
    EXPECT_FALSE(gesture_holds_manual_y(false, false, false));
}

TEST(PlotYAutofitRule, UnchangedRangeNeverCounts)
{
    EXPECT_FALSE(gesture_holds_manual_y(true, false, true));
}

// ---------------------------------------------------------------------------
// Topic monitor columns
// ---------------------------------------------------------------------------

TEST(TopicTableColumns, WidePanelKeepsEveryWantedColumn)
{
    TopicColumnWants wants;
    wants.pubs = wants.subs = wants.bw = true;
    const auto plan                    = plan_topic_columns(1000.0f, wants);
    EXPECT_TRUE(plan.type && plan.hz && plan.age && plan.pubs && plan.subs && plan.bw);
    EXPECT_TRUE(plan.actions);
}

TEST(TopicTableColumns, NarrowPanelGivesTheNameItsMinimumFirst)
{
    for (float w : {200.0f, 260.0f, 300.0f, 360.0f, 420.0f, 520.0f})
    {
        const auto plan = plan_topic_columns(w, TopicColumnWants{});
        EXPECT_GE(topic_name_column_width(w, plan), std::min(w, kTopicNameMinW)) << "width " << w;
    }
}

TEST(TopicTableColumns, ColumnsDropInPriorityOrder)
{
    const TopicColumnWants wants;   // type, hz, age
    // Just room for the name and the rate.
    auto plan = plan_topic_columns(kTopicNameMinW + kTopicColHzW + 1.0f, wants);
    EXPECT_TRUE(plan.hz);
    EXPECT_FALSE(plan.age);
    EXPECT_FALSE(plan.type);
    EXPECT_FALSE(plan.actions);

    // No room: the name alone.
    plan = plan_topic_columns(kTopicNameMinW, wants);
    EXPECT_FALSE(plan.hz || plan.age || plan.type || plan.actions);
}

TEST(TopicTableColumns, IconsGoBeforeTheNameIsSqueezed)
{
    const TopicColumnWants wants;
    const float            w    = kTopicNameMinW + kTopicColHzW + kTopicColAgeW + kTopicColTypeW;
    const auto             plan = plan_topic_columns(w, wants);
    EXPECT_TRUE(plan.type);
    EXPECT_FALSE(plan.actions);   // 84 px more are needed for the icons
    EXPECT_GE(topic_name_column_width(w, plan), kTopicNameMinW);
}

TEST(TopicTableColumns, SwitchedOffColumnsStayOff)
{
    TopicColumnWants wants;
    wants.type      = false;
    wants.hz        = false;
    const auto plan = plan_topic_columns(2000.0f, wants);
    EXPECT_FALSE(plan.type);
    EXPECT_FALSE(plan.hz);
    EXPECT_TRUE(plan.age);
}

// ---------------------------------------------------------------------------
// Header stamp latency
// ---------------------------------------------------------------------------

namespace
{

FieldDescriptor leaf(const char* name, FieldType t)
{
    FieldDescriptor f;
    f.name = name;
    f.type = t;
    return f;
}

MessageSchema stamped_schema()
{
    FieldDescriptor stamp  = leaf("stamp", FieldType::Message);
    stamp.children         = {leaf("sec", FieldType::Int32), leaf("nanosec", FieldType::Uint32)};
    FieldDescriptor header = leaf("header", FieldType::Message);
    header.children        = {stamp, leaf("frame_id", FieldType::String)};
    MessageSchema s;
    s.type_name = "sensor_msgs/msg/Imu";
    s.fields    = {header, leaf("orientation", FieldType::Message)};
    return s;
}

std::vector<uint8_t> cdr_le(int32_t sec, uint32_t nsec)
{
    std::vector<uint8_t> b = {0x00, 0x01, 0x00, 0x00};
    for (uint32_t v : {static_cast<uint32_t>(sec), nsec})
        for (int i = 0; i < 4; ++i)
            b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
    b.push_back(0x05);   // the start of the next field
    return b;
}

}   // namespace

TEST(TopicHeaderStamp, ImuStyleSchemaHasAHeader)
{
    EXPECT_TRUE(schema_starts_with_header_stamp(stamped_schema()));
}

TEST(TopicHeaderStamp, SchemasWithoutALeadingStampedHeaderDoNot)
{
    MessageSchema twist;
    twist.type_name = "geometry_msgs/msg/Twist";
    twist.fields    = {leaf("linear", FieldType::Message), leaf("angular", FieldType::Message)};
    EXPECT_FALSE(schema_starts_with_header_stamp(twist));
    EXPECT_FALSE(schema_starts_with_header_stamp(MessageSchema{}));

    MessageSchema late = stamped_schema();
    std::swap(late.fields[0], late.fields[1]);   // header is not the first field
    EXPECT_FALSE(schema_starts_with_header_stamp(late));

    MessageSchema no_stamp = stamped_schema();
    no_stamp.fields[0].children.erase(no_stamp.fields[0].children.begin());
    EXPECT_FALSE(schema_starts_with_header_stamp(no_stamp));
}

TEST(TopicHeaderStamp, ReadsLittleEndianStamp)
{
    const auto bytes = cdr_le(1700000000, 250000000);
    const auto ns    = cdr_leading_header_stamp_ns(bytes);
    ASSERT_TRUE(ns.has_value());
    EXPECT_EQ(*ns, 1700000000LL * 1000000000LL + 250000000LL);
}

TEST(TopicHeaderStamp, ReadsBigEndianStamp)
{
    // sec = 5, nanosec = 7, big endian.
    const std::vector<uint8_t> bytes = {0x00, 0x00, 0x00, 0x00, 0, 0, 0, 5, 0, 0, 0, 7, 0x01};
    const auto                 ns    = cdr_leading_header_stamp_ns(bytes);
    ASSERT_TRUE(ns.has_value());
    EXPECT_EQ(*ns, 5LL * 1000000000LL + 7LL);
}

TEST(TopicHeaderStamp, RejectsShortOrUnknownEncodings)
{
    EXPECT_FALSE(cdr_leading_header_stamp_ns(std::vector<uint8_t>{0, 1, 0, 0, 1, 2, 3}));
    auto bytes = cdr_le(10, 10);
    bytes[1]   = 0x07;   // not plain CDR
    EXPECT_FALSE(cdr_leading_header_stamp_ns(bytes));
    EXPECT_FALSE(cdr_leading_header_stamp_ns(cdr_le(10, 2000000000u)));   // nanosec out of range
}

TEST(TopicHeaderStamp, LatencyIsArrivalMinusStamp)
{
    const int64_t stamp = 1700000000LL * 1000000000LL;
    EXPECT_EQ(header_latency_us(stamp + 2'500'000, stamp), 2500);
}

TEST(TopicHeaderStamp, UnusableStampsGiveNoLatency)
{
    const int64_t now = 1700000000LL * 1000000000LL;
    EXPECT_EQ(header_latency_us(now, 0), -1);                             // unstamped
    EXPECT_EQ(header_latency_us(now, now + 1'000'000), -1);               // from the future
    EXPECT_EQ(header_latency_us(now, now - 7200LL * 1000000000LL), -1);   // simulation / replay
}
