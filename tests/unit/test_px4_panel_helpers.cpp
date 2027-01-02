// Tests for the ImGui-free PX4 panel helpers: Parameters-table sorting and
// stable widget labels for live telemetry rows.

#include <gtest/gtest.h>

#include "adapters/px4/logs/px4_log_helpers.hpp"

#include <cmath>
#include <string>
#include <vector>

using namespace spectra::px4;

namespace
{

ULogParameter make_float(const std::string& key, float v)
{
    ULogParameter p;
    p.key         = key;
    p.is_float    = true;
    p.value_float = v;
    return p;
}

ULogParameter make_int(const std::string& key, int32_t v)
{
    ULogParameter p;
    p.key       = key;
    p.is_float  = false;
    p.value_int = v;
    return p;
}

std::vector<std::string> keys_in_order(const std::vector<ULogParameter>& params,
                                       const std::vector<size_t>&        order)
{
    std::vector<std::string> out;
    for (size_t i : order)
        out.push_back(params[i].key);
    return out;
}

// Unsorted on purpose: file order differs from every sort order tested.
std::vector<ULogParameter> sample_params()
{
    return {
        make_float("MC_ROLL_P", 6.5f),
        make_int("SYS_AUTOSTART", 4001),
        make_float("BAT_LOW_THR", 0.15f),
        make_int("COM_ARM_WO_GPS", 1),
        make_float("MPC_XY_VEL_MAX", 12.0f),
    };
}

}   // namespace

TEST(MetadataTextTest, TimesReadAsOnThePlots)
{
    EXPECT_EQ(plot_time_text(12.34, false), "12.340 s");
    EXPECT_EQ(plot_time_text(12.0 * 3600.0 + 15.123, true), "12:00:15.123");
    EXPECT_EQ(ruler_time_text(300.0, false), "300 s");
    EXPECT_EQ(ruler_time_text(-0.0001, false), "0 s");
    EXPECT_EQ(ruler_time_text(300.5, false), "300.500 s");
    EXPECT_EQ(ruler_time_text(12.0 * 3600.0, true), "12:00:00");
}

TEST(MetadataTextTest, ReleaseAndUtc)
{
    EXPECT_EQ(px4_release_text(0x010F02FF), "1.15.2");
    EXPECT_EQ(px4_release_text(0x01100083), "1.16.0 beta 3");
    EXPECT_EQ(px4_release_text(0x011000C1), "1.16.0 rc 1");
    EXPECT_EQ(px4_release_text(0), "");
    EXPECT_EQ(utc_text(1772366415000000), "2026-03-01 12:00:15 UTC");
}

TEST(Px4PanelHelpers, NoSortKeysKeepsFileOrder)
{
    auto params = sample_params();
    auto order  = sorted_parameter_indices(params, {});
    EXPECT_EQ(order, (std::vector<size_t>{0, 1, 2, 3, 4}));
}

TEST(Px4PanelHelpers, SortByNameAscendingAndDescending)
{
    auto         params = sample_params();
    ParamSortKey asc{ParamSortColumn::Name, true};
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, {&asc, 1})),
              (std::vector<std::string>{"BAT_LOW_THR",
                                        "COM_ARM_WO_GPS",
                                        "MC_ROLL_P",
                                        "MPC_XY_VEL_MAX",
                                        "SYS_AUTOSTART"}));

    ParamSortKey desc{ParamSortColumn::Name, false};
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, {&desc, 1})),
              (std::vector<std::string>{"SYS_AUTOSTART",
                                        "MPC_XY_VEL_MAX",
                                        "MC_ROLL_P",
                                        "COM_ARM_WO_GPS",
                                        "BAT_LOW_THR"}));
}

TEST(Px4PanelHelpers, SortByValueIsNumericAcrossTypes)
{
    auto         params = sample_params();
    ParamSortKey asc{ParamSortColumn::Value, true};
    // 0.15 < 1 < 6.5 < 12 < 4001 — a string compare would put "12.0" before "6.5".
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, {&asc, 1})),
              (std::vector<std::string>{"BAT_LOW_THR",
                                        "COM_ARM_WO_GPS",
                                        "MC_ROLL_P",
                                        "MPC_XY_VEL_MAX",
                                        "SYS_AUTOSTART"}));

    ParamSortKey desc{ParamSortColumn::Value, false};
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, {&desc, 1})).front(),
              "SYS_AUTOSTART");
}

TEST(Px4PanelHelpers, SortByValueHandlesNegatives)
{
    std::vector<ULogParameter> params = {make_int("A", 2),
                                         make_float("B", -3.5f),
                                         make_int("C", -1)};
    ParamSortKey               asc{ParamSortColumn::Value, true};
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, {&asc, 1})),
              (std::vector<std::string>{"B", "C", "A"}));
}

TEST(Px4PanelHelpers, SortByTypeIsStableAndSupportsSecondaryKey)
{
    auto         params = sample_params();
    ParamSortKey type_only{ParamSortColumn::Type, true};
    // "float" < "int32"; ties keep file order.
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, {&type_only, 1})),
              (std::vector<std::string>{"MC_ROLL_P",
                                        "BAT_LOW_THR",
                                        "MPC_XY_VEL_MAX",
                                        "SYS_AUTOSTART",
                                        "COM_ARM_WO_GPS"}));

    std::vector<ParamSortKey> type_then_name = {{ParamSortColumn::Type, false},
                                                {ParamSortColumn::Name, true}};
    EXPECT_EQ(keys_in_order(params, sorted_parameter_indices(params, type_then_name)),
              (std::vector<std::string>{"COM_ARM_WO_GPS",
                                        "SYS_AUTOSTART",
                                        "BAT_LOW_THR",
                                        "MC_ROLL_P",
                                        "MPC_XY_VEL_MAX"}));
}

TEST(Px4PanelHelpers, SortEmptyParameterSet)
{
    std::vector<ULogParameter> params;
    ParamSortKey               asc{ParamSortColumn::Name, true};
    EXPECT_TRUE(sorted_parameter_indices(params, {&asc, 1}).empty());
}

TEST(Px4PanelHelpers, ParameterTypeAndNumericValue)
{
    EXPECT_STREQ(parameter_type_name(make_float("X", 1.0f)), "float");
    EXPECT_STREQ(parameter_type_name(make_int("X", 1)), "int32");
    EXPECT_DOUBLE_EQ(parameter_numeric_value(make_int("X", -7)), -7.0);
    EXPECT_DOUBLE_EQ(parameter_numeric_value(make_float("X", 0.5f)), 0.5);
}

// ImGui hashes only the text after "###"; return that part.
static std::string id_part(const std::string& label)
{
    auto pos = label.find("###");
    return pos == std::string::npos ? label : label.substr(pos + 3);
}

TEST(Px4PanelHelpers, LiveFieldLabelIdIsIndependentOfValue)
{
    const std::string a = live_field_label("roll", 0.1234);
    const std::string b = live_field_label("roll", -98.7);
    EXPECT_NE(a, b);                     // display text changes...
    EXPECT_EQ(id_part(a), id_part(b));   // ...but the ImGui ID does not.
    EXPECT_EQ(id_part(a), "roll");
    EXPECT_EQ(a.substr(0, a.find("###")), "roll = 0.1234");
    EXPECT_NE(id_part(live_field_label("pitch", 0.1234)), id_part(a));
}

TEST(Px4PanelHelpers, LiveChannelLabelIdIsIndependentOfFieldCount)
{
    const std::string a = live_channel_label("ATTITUDE", 3);
    const std::string b = live_channel_label("ATTITUDE", 7);
    EXPECT_EQ(id_part(a), id_part(b));
    EXPECT_EQ(id_part(a), "ATTITUDE");
    EXPECT_EQ(b.substr(0, b.find("###")), "ATTITUDE (7 fields)");
}

TEST(Px4PanelHelpers, LiveLabelsShowRateAndUnit)
{
    const std::string ch = live_channel_label("ATTITUDE@2:1", 7, 49.96);
    EXPECT_EQ(id_part(ch), "ATTITUDE@2:1");
    EXPECT_NE(ch.find("50"), std::string::npos) << ch;
    EXPECT_NE(ch.find("Hz"), std::string::npos) << ch;

    EXPECT_EQ(live_field_label("time_usec", 103720000.0, "us", /*whole=*/true),
              "time_usec = 103720000 us###time_usec");
    EXPECT_EQ(live_field_label("voltage_battery", std::nan(""), "V"),
              "voltage_battery = n/a###voltage_battery");
    const std::string f = live_field_label("voltage_battery", 16.2, "V");
    EXPECT_EQ(id_part(f), "voltage_battery");
    EXPECT_EQ(f.substr(0, f.find("###")), "voltage_battery = 16.2000 V");
}

TEST(Px4PanelHelpers, StableLabelFormat)
{
    EXPECT_EQ(stable_label("shown", "id"), "shown###id");
}

TEST(Px4PanelHelpers, ParseFieldKeySplitsArrayElements)
{
    const FieldKey plain = parse_field_key("roll");
    EXPECT_EQ(plain.name, "roll");
    EXPECT_EQ(plain.array_idx, -1);
    const FieldKey elem = parse_field_key("q[3]");
    EXPECT_EQ(elem.name, "q");
    EXPECT_EQ(elem.array_idx, 3);
}

TEST(Px4PanelHelpers, DragPayloadTruncatesLongNames)
{
    const std::string         long_topic(300, 't');
    const Px4FieldDragPayload p = make_field_drag_payload(long_topic, "x", 2, true);
    EXPECT_EQ(std::string(p.topic).size(), sizeof(p.topic) - 1);
    EXPECT_STREQ(p.field, "x");
    EXPECT_EQ(p.array_idx, 2);
    EXPECT_TRUE(p.live);

    const Px4FieldDragPayload topic_only = make_field_drag_payload("battery_status", "");
    EXPECT_STREQ(topic_only.topic, "battery_status");
    EXPECT_STREQ(topic_only.field, "");
    EXPECT_FALSE(topic_only.live);
}

namespace
{
// Every character is 10 px wide.
float ten_px_per_char(const std::string& s)
{
    return static_cast<float>(s.size()) * 10.0f;
}
}   // namespace

TEST(Px4PanelHelpers, StatusLineShowsEverythingWhenItFits)
{
    const std::vector<StatusItem> items = {{"ULog: a.ulg", 0}, {"Topics: 3", 1}};
    EXPECT_EQ(fit_status_line(items, 1000.0f, ten_px_per_char, " | "), "ULog: a.ulg | Topics: 3");
}

TEST(Px4PanelHelpers, StatusLineDropsWholeLeastImportantItemsInsteadOfCuttingWords)
{
    const std::vector<StatusItem> items = {{"ULog: a.ulg", 0},
                                           {"Duration: 40.2 s", 1},
                                           {"Topics: 161", 2},
                                           {"Messages: 20491", 3}};
    // ULog + Duration + Topics = 11 + 16 + 11 chars plus two 3-char separators = 44 chars.
    EXPECT_EQ(fit_status_line(items, 440.0f, ten_px_per_char, " | "),
              "ULog: a.ulg | Duration: 40.2 s | Topics: 161");
    // One character less than that: Topics goes, nothing is cut.
    EXPECT_EQ(fit_status_line(items, 439.0f, ten_px_per_char, " | "),
              "ULog: a.ulg | Duration: 40.2 s");
    // Display order is kept even when a later item is the more important one.
    const std::vector<StatusItem> swapped = {{"Fields: 4", 1}, {"Live: host", 0}};
    EXPECT_EQ(fit_status_line(swapped, 100.0f, ten_px_per_char, " | "), "Live: host");
}

TEST(Px4PanelHelpers, StatusLineKeepsTheStartAndEndOfAnItemThatAloneIsTooWide)
{
    const std::vector<StatusItem> items = {{"ULog: a_very_long_flight_log_name.ulg", 0},
                                           {"Topics: 3", 1}};
    const std::string             line  = fit_status_line(items, 200.0f, ten_px_per_char);
    EXPECT_LE(ten_px_per_char(line), 200.0f);
    EXPECT_EQ(line.substr(0, 3), "ULo");
    EXPECT_EQ(line.substr(line.size() - 4), ".ulg");
    EXPECT_NE(line.find("..."), std::string::npos);
    EXPECT_TRUE(fit_status_line({}, 200.0f, ten_px_per_char).empty());
}

// ---------------------------------------------------------------------------
// Topic tree
// ---------------------------------------------------------------------------

TEST(Px4PanelHelpers, TopicRateIsTheMeanOverTheLog)
{
    EXPECT_DOUBLE_EQ(topic_rate_hz(201, 1'000'000, 2'000'000), 200.0);
    EXPECT_EQ(topic_rate_hz(0, 0, 0), 0.0);
    EXPECT_EQ(topic_rate_hz(1, 5, 5), 0.0);
    EXPECT_EQ(topic_rate_hz(3, 10, 5), 0.0);
}

TEST(Px4PanelHelpers, TopicLabelHasCountAndRateAndAStableId)
{
    EXPECT_EQ(log_topic_label("sensor_gyro[1]", 12034, 199.96),
              "sensor_gyro[1] (12034, 200.0 Hz)###sensor_gyro[1]");
    EXPECT_EQ(log_topic_label("home_position", 3, 0.04),
              "home_position (3, 0.04 Hz)###home_position");
    EXPECT_EQ(log_topic_label("home_position", 1, 0.0), "home_position (1)###home_position");
}

TEST(Px4PanelHelpers, FilterMatchesTopicsAndFields)
{
    const std::vector<std::string> fields{"timestamp", "xyz[0]", "xyz[1]", "temperature"};

    // Nothing typed: everything, closed.
    auto m = match_topic("sensor_accel", fields, "");
    EXPECT_TRUE(m.shown);
    EXPECT_FALSE(m.by_field);
    EXPECT_EQ(m.fields.size(), 4u);

    // The topic matches: all of its fields.
    m = match_topic("sensor_accel", fields, "ACCEL");
    EXPECT_TRUE(m.shown);
    EXPECT_FALSE(m.by_field);
    EXPECT_EQ(m.fields.size(), 4u);

    // Only a field matches: that field, and the topic opens.
    m = match_topic("sensor_accel", fields, "temp");
    EXPECT_TRUE(m.by_field);
    EXPECT_EQ(m.fields, (std::vector<size_t>{3}));

    // topic.field, as plots and formulas write it.
    m = match_topic("sensor_accel", fields, "accel.xyz");
    EXPECT_TRUE(m.by_field);
    EXPECT_EQ(m.fields, (std::vector<size_t>{1, 2}));

    EXPECT_FALSE(match_topic("sensor_accel", fields, "gyro").shown);
    // A topic without plottable fields can still be found by name.
    EXPECT_TRUE(match_topic("vehicle_command", {}, "command").shown);
}

// QA S1-22: each space-separated word must match, as in the Data sidebar.
TEST(Px4PanelHelpers, FilterMatchesEveryWordOfAMultiWordQuery)
{
    const std::vector<std::string> fields{"timestamp", "x", "vx", "vy"};

    auto m = match_topic("vehicle_local_position", fields, "local_position vx");
    EXPECT_TRUE(m.shown);
    EXPECT_TRUE(m.by_field);
    EXPECT_EQ(m.fields, (std::vector<size_t>{2}));

    // All words in the topic name: the whole topic.
    m = match_topic("vehicle_local_position", fields, "vehicle  position");
    EXPECT_TRUE(m.shown);
    EXPECT_FALSE(m.by_field);
    EXPECT_EQ(m.fields.size(), 4u);

    EXPECT_FALSE(match_topic("vehicle_local_position", fields, "local gyro").shown);
}

// ---------------------------------------------------------------------------
// Log messages
// ---------------------------------------------------------------------------

TEST(Px4PanelHelpers, LogMessagesAreFilteredBySeverityAndText)
{
    std::vector<ULogLogMessage> logs;
    const auto                  add = [&logs](uint8_t level, const char* text)
    {
        ULogLogMessage m;
        m.log_level = level;
        m.message   = text;
        logs.push_back(m);
    };
    add('6', "Takeoff detected");
    add('3', "Critical battery");
    add('7', "debug: takeoff ramp");
    add('4', "GPS glitch");
    add('0', "Emergency");
    add(9, "odd level");

    using Rows = std::vector<size_t>;
    EXPECT_EQ(visible_log_messages(logs, LogSeverityFilter::All, ""), (Rows{0, 1, 2, 3, 4, 5}));
    EXPECT_EQ(visible_log_messages(logs, LogSeverityFilter::Info, ""), (Rows{0, 1, 3, 4, 5}));
    EXPECT_EQ(visible_log_messages(logs, LogSeverityFilter::Warning, ""), (Rows{1, 3, 4, 5}));
    EXPECT_EQ(visible_log_messages(logs, LogSeverityFilter::Error, ""), (Rows{1, 4, 5}));
    EXPECT_EQ(visible_log_messages(logs, LogSeverityFilter::All, "TAKEOFF"), (Rows{0, 2}));
    EXPECT_EQ(visible_log_messages(logs, LogSeverityFilter::Info, "takeoff"), (Rows{0}));
    EXPECT_TRUE(visible_log_messages({}, LogSeverityFilter::All, "").empty());
}

TEST(Px4PanelHelpers, ALogMessageIsSplitFromItsModule)
{
    using Parts = std::pair<std::string_view, std::string_view>;
    EXPECT_EQ(split_log_module("[commander] Takeoff detected"),
              (Parts{"[commander]", "Takeoff detected"}));
    EXPECT_EQ(split_log_module("[mavlink]\tdone"), (Parts{"[mavlink]", "done"}));
    EXPECT_EQ(split_log_module("Takeoff [now]"), (Parts{"", "Takeoff [now]"}));
    EXPECT_EQ(split_log_module("[two words] x"), (Parts{"", "[two words] x"}));
    EXPECT_EQ(split_log_module("[alone]"), (Parts{"", "[alone]"}));
    EXPECT_EQ(split_log_module("[] x"), (Parts{"", "[] x"}));
    EXPECT_EQ(split_log_module("[open"), (Parts{"", "[open"}));
    EXPECT_EQ(split_log_module(""), (Parts{"", ""}));
}

TEST(Px4PanelHelpers, LogSeverityTones)
{
    for (const char level : {'0', '1', '2', '3'})
        EXPECT_EQ(log_severity_tone(static_cast<uint8_t>(level)), LogSeverityTone::Error);
    EXPECT_EQ(log_severity_tone('4'), LogSeverityTone::Warning);
    EXPECT_EQ(log_severity_tone('5'), LogSeverityTone::Normal);
    EXPECT_EQ(log_severity_tone('6'), LogSeverityTone::Normal);
    EXPECT_EQ(log_severity_tone('7'), LogSeverityTone::Muted);
    EXPECT_EQ(log_severity_tone(0), LogSeverityTone::Normal);
}

TEST(Px4PanelHelpers, BuildParameterRowsOuterJoinsComparisonOnlyParameters)
{
    const std::vector<ULogParameter> primary   = {make_float("MC_ROLL_P", 6.5f),
                                                  make_int("SYS_AUTOSTART", 4001)};
    const std::vector<ULogParameter> secondary = {make_float("MC_ROLL_P", 7.0f),
                                                  make_float("ONLY_IN_B", 1.25f)};
    const auto rows = build_parameter_rows(primary, {}, ParamDefaultLookup{}, true, secondary);
    ASSERT_EQ(rows.size(), 3u);

    // MC_ROLL_P present in both and changed.
    EXPECT_EQ(rows[0].param.key, "MC_ROLL_P");
    EXPECT_FALSE(rows[0].missing_in_primary);
    EXPECT_TRUE(rows[0].has_other);
    EXPECT_TRUE(rows[0].differs_from_other);

    // SYS_AUTOSTART only in primary.
    EXPECT_EQ(rows[1].param.key, "SYS_AUTOSTART");
    EXPECT_FALSE(rows[1].missing_in_primary);
    EXPECT_FALSE(rows[1].has_other);
    EXPECT_TRUE(rows[1].differs_from_other);

    // ONLY_IN_B only in comparison log (outer-joined).
    EXPECT_EQ(rows[2].param.key, "ONLY_IN_B");
    EXPECT_TRUE(rows[2].missing_in_primary);
    EXPECT_TRUE(rows[2].has_other);
    EXPECT_TRUE(rows[2].differs_from_other);
    EXPECT_DOUBLE_EQ(rows[2].other_value, 1.25);
}

// QA S7-09: the hover text of a field row.
TEST(Px4PanelHelpers, LogFieldSummaryGivesTypeCountRateAndRange)
{
    const std::vector<double> t{0.0, 0.5, 1.0, 1.5, 2.0};
    const std::vector<double> v{1.0f, -2.5f, std::nanf(""), 4.0f, 0.25f};
    EXPECT_EQ(log_field_summary("float", t, v), "float, 5 samples, 2.0 Hz\nmin -2.5, max 4");
    EXPECT_EQ(log_field_summary("", {}, {}), "derived, 0 samples");
    const std::vector<double> slow{0.0, 25.0};
    const std::vector<double> sv{3.0f, 3.0f};
    EXPECT_EQ(log_field_summary("uint8_t", slow, sv), "uint8_t, 2 samples, 0.04 Hz\nmin 3, max 3");
}

// QA S7-09: a ULog file has no units; what is computed from it has.
TEST(Px4PanelHelpers, LogFieldSummaryGivesTheUnitWhenKnown)
{
    const std::vector<double> t{0.0, 1.0};
    const std::vector<double> v{-2.5, 4.0};
    EXPECT_EQ(log_field_summary("", t, v, "deg"),
              "derived, 2 samples, 1.0 Hz\nmin -2.5 deg, max 4 deg");
}
