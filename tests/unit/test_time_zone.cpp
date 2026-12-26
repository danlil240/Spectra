// Time zones of date axes: the clock of a zone, ticks and readouts on both sides
// of a change of the clock, and which zone a figure gets.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <ctime>
#include <sstream>
#include <string>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include "core/datetime_ticks.hpp"
#include "core/time_zone.hpp"
#include "ui/data/series_statistics.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/overlay/axis_readout.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;

namespace
{

constexpr double HOUR = 3600.0;
constexpr double DAY  = 86400.0;
// In Berlin the clock goes from 03:00 back to 02:00, and from 02:00 to 03:00.
constexpr double BACK    = 1792890000.0;   // 2026-10-25 01:00 UTC
constexpr double FORWARD = 1774746000.0;   // 2026-03-29 01:00 UTC

const TimeZone* berlin()
{
    return TimeZone::find("Europe/Berlin");
}

using Labels = std::vector<std::string>;

TickResult ticks(double lo, double hi, const TimeZone* zone)
{
    LinearTickOptions opt;
    opt.axis_px             = 1000.0f;
    opt.target_px           = 110.0f;
    opt.labels_side_by_side = true;
    return generate_datetime_ticks(lo, hi, opt, zone);
}

// The default zone of the test, and "UTC" after it.
struct DefaultZone
{
    explicit DefaultZone(const char* name) { set_default_time_zone(name); }
    ~DefaultZone() { set_default_time_zone("UTC"); }
    DefaultZone(const DefaultZone&)            = delete;
    DefaultZone& operator=(const DefaultZone&) = delete;
};

}   // namespace

// ─── The clock ──────────────────────────────────────────────────────────────

TEST(TimeZone, UtcAndFixedOffsetsNeedNoDatabase)
{
    ASSERT_NE(TimeZone::find("UTC"), nullptr);
    EXPECT_EQ(TimeZone::find("UTC")->offset(BACK), 0);
    ASSERT_NE(TimeZone::find("+05:30"), nullptr);
    EXPECT_EQ(TimeZone::find("+05:30")->offset(BACK), 19800);
    ASSERT_NE(TimeZone::find("-02:00"), nullptr);
    EXPECT_EQ(TimeZone::find("-02:00")->label(0.0, DAY), "UTC-2");
    EXPECT_EQ(utc_offset_label(19800), "UTC+5:30");
}

TEST(TimeZone, UnknownNamesAreNoZone)
{
    for (const char* name : {"", "Nowhere/Town", "../../etc/passwd", "/etc/localtime", "+25:00"})
        EXPECT_EQ(TimeZone::find(name), nullptr) << name;
    // A figure from a computer that knows more zones: UTC, and it says so.
    EXPECT_EQ(TimeZone::of_figure("Nowhere/Town"), TimeZone::find("UTC"));
    EXPECT_EQ(TimeZone::of_figure(""), nullptr);
}

TEST(TimeZone, BothSidesOfAChange)
{
    const TimeZone* zone = berlin();
    if (!zone)
        GTEST_SKIP() << "no time zone database";
    EXPECT_EQ(zone->offset(BACK - 1.0), 7200);
    EXPECT_EQ(zone->offset(BACK), 3600);
    EXPECT_EQ(zone->offset(FORWARD - 1.0), 3600);
    EXPECT_EQ(zone->offset(FORWARD), 7200);
    EXPECT_EQ(zone->changes(FORWARD - DAY, BACK + DAY), (std::vector<double>{FORWARD, BACK}));
    EXPECT_FALSE(zone->repeats(BACK - 3601.0));
    EXPECT_TRUE(zone->repeats(BACK - 3600.0));
    EXPECT_TRUE(zone->repeats(BACK + 3599.0));
    EXPECT_FALSE(zone->repeats(BACK + 3600.0));
    EXPECT_FALSE(zone->repeats(FORWARD));
    EXPECT_EQ(zone->label(BACK - DAY, BACK + DAY), "UTC+2/+1");
    EXPECT_EQ(zone->label(BACK, BACK + DAY), "UTC+1");
}

// The same clock as the C library, which reads the same database.
#if defined(__linux__) || defined(__APPLE__)
TEST(TimeZone, AgreesWithTheSystem)
{
    const char*       tz     = std::getenv("TZ");
    const std::string before = tz ? tz : "";
    for (const char* name : {"Europe/Berlin",
                             "America/New_York",
                             "Asia/Kolkata",
                             "Australia/Lord_Howe",
                             "Pacific/Apia",
                             "Africa/Casablanca",
                             "Asia/Jerusalem"})
    {
        const TimeZone* zone = TimeZone::find(name);
        if (!zone)
            continue;
        ASSERT_EQ(setenv("TZ", name, 1), 0);
        tzset();
        size_t wrong = 0;
        for (double t = -1.0e9; t < 4.0e9; t += 100003.0)
        {
            const std::time_t at = static_cast<std::time_t>(t);
            std::tm           local{};
            localtime_r(&at, &local);
            if (local.tm_gmtoff != zone->offset(t))
                ++wrong;
        }
        EXPECT_EQ(wrong, 0u) << name;
    }
    if (tz)
        setenv("TZ", before.c_str(), 1);
    else
        unsetenv("TZ");
    tzset();
}
#endif

// ─── Ticks and readouts ─────────────────────────────────────────────────────

TEST(TimeZoneTicks, NoTickReadsTheSameWhenTheClockGoesBack)
{
    const TimeZone* zone = berlin();
    if (!zone)
        GTEST_SKIP() << "no time zone database";
    const TickResult r = ticks(BACK - 3.0 * HOUR, BACK + 5.0 * HOUR, zone);
    EXPECT_EQ(r.labels,
              (Labels{"Oct 25",
                      "01:00",
                      "02:00",
                      "02:00 UTC+1",
                      "03:00",
                      "04:00",
                      "05:00",
                      "06:00",
                      "07:00"}));
    EXPECT_EQ(r.offset_label, "2026-10-25 UTC+2/+1");
    // An hour apart, also over the change.
    ASSERT_EQ(r.positions.size(), 9u);
    for (size_t i = 0; i < r.positions.size(); ++i)
        EXPECT_DOUBLE_EQ(r.positions[i], BACK + (static_cast<double>(i) - 3.0) * HOUR);
}

TEST(TimeZoneTicks, TheHourThatIsLeftOutHasNoTick)
{
    const TimeZone* zone = berlin();
    if (!zone)
        GTEST_SKIP() << "no time zone database";
    const TickResult r = ticks(FORWARD - 3.0 * HOUR, FORWARD + 5.0 * HOUR, zone);
    EXPECT_EQ(r.labels,
              (Labels{"23:00",
                      "Mar 29",
                      "01:00",
                      "03:00 UTC+2",
                      "04:00",
                      "05:00",
                      "06:00",
                      "07:00",
                      "08:00"}));
    EXPECT_EQ(r.offset_label, "2026-03-29 UTC+1/+2");
}

TEST(TimeZoneTicks, DaysStartAtMidnightOfTheZone)
{
    const TimeZone* zone = berlin();
    if (!zone)
        GTEST_SKIP() << "no time zone database";
    const TickResult r = ticks(BACK - 5.0 * DAY, BACK + 4.0 * DAY, zone);
    ASSERT_FALSE(r.positions.empty());
    for (const double t : r.positions)
        EXPECT_EQ(format_datetime_readout(t, 1.0, zone).substr(11), "00:00:00");
    EXPECT_EQ(r.offset_label, "2026 UTC+2/+1");
}

// Without a zone nothing changes: no sign of one, and the same places as in UTC.
TEST(TimeZoneTicks, WithoutAZoneThereIsNoSignOfOne)
{
    const TickResult none = ticks(BACK - 3.0 * HOUR, BACK + 5.0 * HOUR, nullptr);
    const TickResult utc  = ticks(BACK - 3.0 * HOUR, BACK + 5.0 * HOUR, TimeZone::find("UTC"));
    EXPECT_EQ(none.offset_label, "2026-10-25");
    EXPECT_EQ(utc.offset_label, "2026-10-25 UTC");
    EXPECT_EQ(none.labels, utc.labels);
    EXPECT_EQ(none.positions, utc.positions);
    // Times of day without a date have no zone.
    EXPECT_EQ(ticks(0.0, 80000.0, TimeZone::find("+02:00")).labels,
              ticks(0.0, 80000.0, nullptr).labels);
}

TEST(TimeZoneReadout, ATimeTheClockShowsTwiceHasItsOffset)
{
    const TimeZone* zone = berlin();
    if (!zone)
        GTEST_SKIP() << "no time zone database";
    EXPECT_EQ(format_datetime_readout(BACK - 3601.0, 1.0, zone), "2026-10-25 01:59:59");
    EXPECT_EQ(format_datetime_readout(BACK - 1800.0, 1.0, zone), "2026-10-25 02:30:00 UTC+2");
    EXPECT_EQ(format_datetime_readout(BACK + 1800.0, 1.0, zone), "2026-10-25 02:30:00 UTC+1");
    EXPECT_EQ(format_datetime_readout(BACK + 3600.0, 1.0, zone), "2026-10-25 03:00:00");
}

// ─── The zone of a figure ───────────────────────────────────────────────────

TEST(FigureTimeZone, ReachesTheTicksAndTheReadouts)
{
    Figure fig({.width = 1000, .height = 400});
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<double>{BACK, BACK + HOUR}, std::vector<double>{1.0, 2.0});
    ax.xaxis_datetime(true);
    fig.compute_layout();
    EXPECT_EQ(ax.compute_x_ticks().offset_label.find("UTC"), std::string::npos);
    fig.time_zone("+05:30");
    fig.compute_layout();
    EXPECT_EQ(ax.compute_x_ticks().offset_label, "2026-10-25 UTC+5:30");
    EXPECT_EQ(ui::format_axis_value(&ax, ui::ReadoutAxis::X, BACK), "2026-10-25 06:30:00");
    EXPECT_EQ(exact_text(&ax, 'x', BACK), "2026-10-25 06:30:00");
    // A subplot added later has it too.
    Axes& below = fig.subplot(2, 1, 2);
    EXPECT_EQ(below.date_zone(), TimeZone::find("+05:30"));
}

TEST(FigureTimeZone, IsSaved)
{
    Figure fig;
    fig.subplot(1, 1, 1).line(std::vector<double>{BACK, BACK + HOUR}, std::vector<double>{1, 2});
    fig.axes()[0]->xaxis_datetime(true);
    fig.time_zone("Europe/Berlin");

    std::stringstream file;
    ASSERT_TRUE(FigureSerializer::save(file, fig));
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(file, loaded));
    EXPECT_EQ(loaded.time_zone(), "Europe/Berlin");

    std::vector<Figure*> figs{&fig};
    const std::string    json =
        Workspace::serialize_json(Workspace::capture(figs, 0, "night", true, 320.0f, false));
    WorkspaceData data;
    ASSERT_TRUE(Workspace::deserialize_json(json, data));
    Figure fresh;
    fresh.subplot(1, 1, 1);
    std::vector<Figure*> targets{&fresh};
    ASSERT_TRUE(Workspace::apply(data, targets));
    EXPECT_EQ(fresh.time_zone(), "Europe/Berlin");

    // A file from before zones leaves the times as they were drawn.
    data.figures[0].time_zone.clear();
    ASSERT_TRUE(Workspace::apply(data, targets));
    EXPECT_EQ(fresh.time_zone(), "");
}

TEST(FigureTimeZone, TheDefaultIsForUnixTimesOnly)
{
    const DefaultZone zone("+02:00");
    Figure            fig;
    Axes&             ax = fig.subplot(1, 1, 1);
    use_default_time_zone(fig);
    EXPECT_EQ(fig.time_zone(), "+02:00");
    // One that has a zone keeps it.
    set_default_time_zone("UTC");
    use_default_time_zone(fig);
    EXPECT_EQ(fig.time_zone(), "+02:00");
    // Dates that say no zone may be of any place.
    fig.time_zone("");
    ax.xaxis_datetime(true);
    use_default_time_zone(fig);
    EXPECT_EQ(fig.time_zone(), "");
}

TEST(FigureTimeZone, UnixTimesAreTold)
{
    Figure fig;
    Axes&  numbers = fig.subplot(3, 1, 1);
    numbers.line(std::vector<double>{BACK, BACK + HOUR}, std::vector<double>{1, 2});
    EXPECT_TRUE(has_unix_times(numbers));
    Axes& small = fig.subplot(3, 1, 2);
    small.line(std::vector<double>{0.0, 10.0}, std::vector<double>{1, 2});
    EXPECT_FALSE(has_unix_times(small));
    EXPECT_FALSE(has_unix_times(fig.subplot(3, 1, 3)));
}
