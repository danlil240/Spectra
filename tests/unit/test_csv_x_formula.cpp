// An x column made from other columns of a CSV file.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "ui/data/csv_x_formula.hpp"

using namespace spectra;

namespace
{

CsvData ros_log()
{
    return parse_csv_text("header.stamp.sec,header.stamp.nanosec,ax\n"
                          "100,250000000,1\n"
                          "100,750000000,2\n"
                          "101,5,3\n");
}

std::string error_of(const CsvData& data, const std::string& formula)
{
    return CsvFormula(data, formula).error();
}

}   // namespace

TEST(CsvXFormula, SecondsAndNanoseconds)
{
    const CsvData data = ros_log();
    CsvFormula    formula(data, "header_stamp_sec + header_stamp_nanosec / 1e9");
    ASSERT_EQ(formula.error(), "");
    EXPECT_EQ(formula.columns(), (std::vector<size_t>{0, 1}));
    EXPECT_FALSE(formula.is_datetime());
    EXPECT_DOUBLE_EQ(formula.at(0), 100.25);
    EXPECT_EQ(formula.values(), (std::vector<double>{100.25, 100.75, 101.000000005}));
    EXPECT_TRUE(std::isnan(formula.at(3))) << "no such row";
}

TEST(CsvXFormula, NanosecondsStayWhenTheStartIsTakenOff)
{
    const CsvData data = parse_csv_text("sec,nanosec\n1767000000,1\n1767000000,2\n");
    CsvFormula    formula(data, "sec - 1767000000 + nanosec / 1e9");
    ASSERT_EQ(formula.error(), "");
    EXPECT_DOUBLE_EQ(formula.at(1) - formula.at(0), 1e-9);
}

TEST(CsvXFormula, ColumnNames)
{
    // Twins, a constant's name, no name, one that no formula can write, and text.
    const CsvData data =
        parse_csv_text("Temp [degC],a b,a-b,e,,\u6e29\u5ea6,status\n1,2,3,4,5,6,ok\n");
    ASSERT_EQ(data.num_cols, 7u);
    EXPECT_EQ(
        csv_formula_names(data),
        (std::vector<std::string>{"Temp_degC", "col2", "col3", "col4", "col5", "col6", "status"}));
    for (size_t c = 0; c < 6; ++c)
    {
        CsvFormula by_name(data, csv_formula_names(data)[c]);
        ASSERT_EQ(by_name.error(), "") << c;
        EXPECT_EQ(by_name.columns(), std::vector<size_t>{c});
        // The number of a column works for every one of them.
        EXPECT_EQ(CsvFormula(data, "col" + std::to_string(c + 1)).columns(),
                  std::vector<size_t>{c});
    }
    EXPECT_NE(error_of(data, "a_b").find("a_b"), std::string::npos) << "which of the two?";
}

TEST(CsvXFormula, AHeaderWinsOverTheNumberOfAColumn)
{
    const CsvData data = parse_csv_text("col0,col1,col2,\n10,11,12,13\n");
    EXPECT_EQ(CsvFormula(data, "col1").at(0), 11.0);
    EXPECT_EQ(CsvFormula(data, "col2").at(0), 12.0);
    EXPECT_EQ(CsvFormula(data, "col4").at(0), 13.0);

    // The first column has no name of its own, and "col1" is another one.
    const CsvData taken = parse_csv_text(",col1\n10,11\n");
    const auto    names = csv_formula_names(taken);
    EXPECT_EQ(names[1], "col1");
    EXPECT_NE(names[0], "col1");
    EXPECT_EQ(CsvFormula(taken, names[0]).at(0), 10.0) << names[0];
}

TEST(CsvXFormula, SaysWhatIsWrong)
{
    const CsvData data = parse_csv_text("sec,nanosec,status\n1,2,ok\n3,4,bad\n");
    EXPECT_NE(error_of(data, "sec + nanosecs").find("'nanosecs'"), std::string::npos);
    EXPECT_NE(error_of(data, "sec + status").find("status is a text column"), std::string::npos)
        << error_of(data, "sec + status");
    EXPECT_NE(error_of(data, "sec +"), "");
    EXPECT_NE(error_of(data, ""), "");
    EXPECT_NE(error_of(data, "   "), "");
    EXPECT_NE(error_of(data, "2 * 3").find("column"), std::string::npos);
    EXPECT_NE(error_of(data, "integ(sec)").find("time"), std::string::npos);
    EXPECT_TRUE(CsvFormula(data, "sec + nanosecs").values().empty());
    // The names as they stand in the file.
    EXPECT_NE(error_of(ros_log(), "header.stamp.sec * 2").find("header_stamp_sec"),
              std::string::npos)
        << error_of(ros_log(), "header.stamp.sec * 2");
}

// ─── Text columns, compared with a word ─────────────────────────────────────

namespace
{

CsvData oven_log()
{
    return parse_csv_text("t,state,v\n0,RAMP,1\n1,STABLE,2\n2,,3\n3,STABLE,4\n4,FAULT,5\n");
}

// "0 1 - 3": the values, "-" for none.
std::string text_of(const std::vector<double>& values)
{
    std::string out;
    for (const double v : values)
        out += (out.empty() ? "" : " ") + (std::isnan(v) ? "-" : std::to_string(std::lround(v)));
    return out;
}

}   // namespace

TEST(CsvXFormula, ATextColumnIsComparedWithAWord)
{
    const CsvData data = oven_log();
    CsvFormula    stable(data, "state == \"STABLE\" ? t : nan");
    ASSERT_EQ(stable.error(), "");
    EXPECT_EQ(stable.columns(), (std::vector<size_t>{1, 0}));
    EXPECT_EQ(text_of(stable.values()), "- 1 - 3 -");
    EXPECT_EQ(text_of(CsvFormula(data, "state != 'FAULT' ? t : nan").values()), "0 1 - 3 -");
    EXPECT_EQ(text_of(CsvFormula(data, "t + 10 * (col2 == \"RAMP\")").values()), "10 1 - 3 4");

    // A word is no name, also when it reads like a number that a column is called after.
    const CsvData named = parse_csv_text("t,e,heater state\n0,5,e\n1,6,f\n");
    CsvFormula    e(named, "heater_state == \"e\" ? t : nan");
    EXPECT_EQ(e.error(), "");
    EXPECT_EQ(text_of(e.values()), "0 -");

    const CsvData days = parse_csv_text("day,state\n2024-03-10,A\n2024-03-11,B\n");
    EXPECT_TRUE(CsvFormula(days, "state == \"B\" ? day : nan").is_datetime());
}

TEST(CsvXFormula, SaysWhichWordsATextColumnHas)
{
    const CsvData data = oven_log();
    EXPECT_EQ(error_of(data, "state == \"STABEL\" ? t : nan"),
              "state is never \"STABEL\". It has RAMP, STABLE, FAULT");
    EXPECT_EQ(error_of(data, "v == \"OK\" ? t : nan"),
              "v holds numbers, it cannot be compared with \"OK\"");
    EXPECT_EQ(error_of(data, "state == \"RAMP\" ? state : t"),
              "state is a text column: compare it with a word, as in state == \"RAMP\"");
    std::string many = "t,id\n";
    for (int i = 0; i < 200; ++i)
        many += std::to_string(i) + ",n" + std::to_string(i) + "\n";
    EXPECT_NE(error_of(parse_csv_text(many), "id == \"n1\" ? t : nan").find("too many"),
              std::string::npos);
}

// The file grows, or is another run: nothing is equal to a word that is not there.
TEST(CsvXFormula, AWordMayComeLater)
{
    const CsvData data = parse_csv_text("t,state,late\n0,RAMP,\n1,RAMP,\n");
    const auto    x_of = [&](const std::string& formula)
    {
        CsvFormula x(data, formula, CsvNewWord::MayCome);
        EXPECT_EQ(x.error(), "") << formula;
        return text_of(x.values());
    };
    EXPECT_NE(error_of(data, "state != \"FAULT\" ? t : nan"), "");
    EXPECT_EQ(x_of("state != \"FAULT\" ? t : nan"), "0 1");
    EXPECT_EQ(x_of("state == \"STABLE\" ? t : nan"), "- -");
    EXPECT_EQ(x_of("state == \"STABLE\" || state == \"RAMP\" ? t : nan"), "0 1");
    EXPECT_EQ(x_of("late == \"ON\" ? t : nan"), "- -") << "no word so far";
    EXPECT_NE(CsvFormula(data, "t == \"ON\"", CsvNewWord::MayCome).error(), "");

    std::string   error = "?";
    const CsvData with =
        csv_with_x_formula(data, "state != \"FAULT\" ? t : nan", "", &error, CsvNewWord::MayCome);
    EXPECT_EQ(error, "");
    EXPECT_EQ(with.num_cols, 4u);
}

TEST(CsvXFormula, AMissingValueIsAGap)
{
    const CsvData data = parse_csv_text("sec,nanosec,v\n1,0,1\n2,,2\n,5,3\n4,0,4\n");
    CsvFormula    formula(data, "sec + nanosec / 1e9");
    ASSERT_EQ(formula.error(), "");
    const std::vector<double> x = formula.values();
    ASSERT_EQ(x.size(), 4u);
    EXPECT_EQ(x[0], 1.0);
    EXPECT_TRUE(std::isnan(x[1]));
    EXPECT_TRUE(std::isnan(x[2]));
    EXPECT_EQ(x[3], 4.0);
    EXPECT_TRUE(std::isnan(CsvFormula(data, "sec * inf").at(0))) << "nowhere on an axis";
}

TEST(CsvXFormula, DatesStayDates)
{
    const CsvData data =
        parse_csv_text("date,time,ms,v\n2024-03-10,09:30:00,250,1\n2024-03-10,09:30:01,0,2\n");
    ASSERT_TRUE(data.is_datetime(0));
    ASSERT_TRUE(data.is_datetime(1));
    CsvFormula formula(data, "date + time + ms / 1e3");
    ASSERT_EQ(formula.error(), "");
    EXPECT_TRUE(formula.is_datetime());
    EXPECT_DOUBLE_EQ(formula.at(0), 1710063000.25);
    EXPECT_FALSE(CsvFormula(data, "ms + v").is_datetime());
}

// The time between two dates is not a date in 1970.
TEST(CsvXFormula, TheTimeBetweenDatesIsNoDate)
{
    const CsvData data = parse_csv_text(
        "start,end,ms\n,2024-03-11 09:30:00,1\n2024-03-10 09:30:00,2024-03-11 09:30:00,2\n");
    ASSERT_TRUE(data.is_datetime(0));
    CsvFormula took(data, "end - start");
    EXPECT_DOUBLE_EQ(took.at(1), 86400.0);
    EXPECT_FALSE(took.is_datetime());
    EXPECT_FALSE(CsvFormula(data, "end * 1000").is_datetime());
    EXPECT_FALSE(CsvFormula(data, "end - 1710000000").is_datetime());
    EXPECT_TRUE(CsvFormula(data, "(start + end) / 2").is_datetime());
    EXPECT_TRUE(CsvFormula(data, "start + ms / 1e3").is_datetime());

    const CsvData clock = parse_csv_text("time,ms\n09:30:00,250\n09:30:01,0\n");
    ASSERT_TRUE(clock.is_datetime(0));
    EXPECT_TRUE(CsvFormula(clock, "time + ms / 1e3").is_datetime());
    EXPECT_FALSE(CsvFormula(clock, "time / 3600").is_datetime()) << "hours";
}

// A recording can begin long before the first row that has every value.
TEST(CsvXFormula, DatesAreToldByTheFirstRowWithAValue)
{
    CsvData data = parse_csv_text("start,end,ms\n2024-03-10 09:30:00,2024-03-11 09:30:00,500\n");
    ASSERT_TRUE(data.is_datetime(0) && data.is_datetime(1));
    const size_t missing = 10'001;
    for (std::vector<double>& column : data.columns)
        column.insert(column.begin(), missing, column.front());
    std::fill_n(data.columns[1].begin(), missing, std::nan(""));
    data.num_rows += missing;

    CsvFormula took(data, "end - start");
    EXPECT_DOUBLE_EQ(took.at(missing), 86400.0);
    EXPECT_FALSE(took.is_datetime());
    EXPECT_TRUE(CsvFormula(data, "end + ms / 1e3").is_datetime());

    // No row tells: nothing to call a date.
    std::fill(data.columns[1].begin(), data.columns[1].end(), std::nan(""));
    EXPECT_FALSE(CsvFormula(data, "end - start").is_datetime());
}

// "e" is 2.718 in every formula: the column of that name needs its number.
TEST(CsvXFormula, AColumnNamedLikeAConstantIsNotMissed)
{
    const CsvData     data  = parse_csv_text("n,e,d\n3,4,1\n");
    const std::string error = CsvFormula(data, "sqrt(n^2 + e^2)").error();
    EXPECT_NE(error.find("col2"), std::string::npos) << error;
    CsvFormula formula(data, "sqrt(n^2 + col2^2) * 1e0 + 2.e0 * 0");
    ASSERT_EQ(formula.error(), "");
    EXPECT_DOUBLE_EQ(formula.at(0), 5.0);
    EXPECT_EQ(CsvFormula(parse_csv_text("n,d\n3,4\n"), "n * e").error(), "");
    EXPECT_EQ(CsvFormula(parse_csv_text("pi,PI\n3,4\n"), "PI").error(), "");
}

// 01/02 is not January in one column and February in the other.
TEST(CsvXFormula, DatesAreReadInOneOrder)
{
    const CsvData data = parse_csv_text("start,end,v\n01/02/2024,02/02/2024,1\n"
                                        "02/02/2024,02/02/2024,2\n01/03/2024,02/03/2024,3\n");
    ASSERT_TRUE(data.ambiguous_date(0) && data.ambiguous_date(1));
    ASSERT_NE(data.date_order(0), data.date_order(1));
    const CsvData with = csv_with_x_formula(data, "end - start", "");
    EXPECT_EQ(with.date_order(0), with.date_order(1));
    EXPECT_EQ(with.columns[3], (std::vector<double>{86400.0, 0.0, 86400.0}));
}

TEST(CsvXFormula, TheResultIsOneMoreColumn)
{
    const CsvData data = ros_log();
    std::string   error;
    const CsvData with = csv_with_x_formula(data, "col1 + col2 / 1e9", "Time (s)", &error);
    EXPECT_EQ(error, "");
    ASSERT_EQ(with.num_cols, 4u);
    EXPECT_EQ(with.header(3), "Time (s)");
    EXPECT_EQ(with.x_formula, "col1 + col2 / 1e9");
    EXPECT_TRUE(with.is_computed(3));
    EXPECT_FALSE(with.is_computed(2));
    EXPECT_TRUE(with.plottable(3));
    EXPECT_FALSE(with.is_datetime(3));
    EXPECT_EQ(with.columns[3], (std::vector<double>{100.25, 100.75, 101.000000005}));
    EXPECT_EQ(with.columns[2], data.columns[2]);

    // Another formula takes its place; its own column is not one to use.
    const CsvData again = csv_with_x_formula(with, "header_stamp_sec * 2", "", &error);
    EXPECT_EQ(error, "");
    ASSERT_EQ(again.num_cols, 4u);
    EXPECT_EQ(again.header(3), "header_stamp_sec * 2");
    EXPECT_EQ(again.columns[3][2], 202.0);
    EXPECT_EQ(csv_formula_names(again).size(), 3u);

    const CsvData failed = csv_with_x_formula(data, "nothing", "", &error);
    EXPECT_NE(error.find("nothing"), std::string::npos);
    EXPECT_EQ(failed.num_cols, 3u);
    EXPECT_EQ(failed.x_formula, "");
}

TEST(CsvXFormula, FindsSecondsAndTheirFraction)
{
    const auto found = [](const std::string& header, const std::string& row)
    { return find_seconds_fraction(parse_csv_text(header + "\n" + row + "\n")); };
    const auto is = [](int seconds, int fraction, CsvFractionUnit unit)
    { return std::optional<CsvSecondsFraction>({seconds, fraction, unit}); };
    using enum CsvFractionUnit;

    EXPECT_EQ(found("ax,sec,nanosec", "1,2,3"), is(1, 2, Nanoseconds));
    EXPECT_EQ(found("secs,nsecs,ax", "1,2,3"), is(0, 1, Nanoseconds));
    EXPECT_EQ(found("Time_s,Time_us", "1,2"), is(0, 1, Microseconds));
    EXPECT_EQ(found("seconds,milliseconds", "1,2"), is(0, 1, Milliseconds));
    // Two stamps: the seconds of the same one.
    EXPECT_EQ(found("a.sec,b.sec,b.nanosec", "1,2,3"), is(1, 2, Nanoseconds));
    EXPECT_EQ(found("t,volt,speed", "1,2,3"), std::nullopt);
    EXPECT_EQ(found("sec,nanosec", "1,text"), std::nullopt);
    EXPECT_EQ(found("nanosec,ax", "1,2"), std::nullopt) << "no seconds";
}

TEST(CsvXFormula, AllOfTheTimeIsNoFraction)
{
    EXPECT_FALSE(find_seconds_fraction(parse_csv_text("t_s,t_ms\n1,1000\n2,2000\n")));
    EXPECT_TRUE(find_seconds_fraction(parse_csv_text("t_s,t_ms\n1,0\n2,999\n")));
}

TEST(CsvXFormula, TheUnitOfAFraction)
{
    const CsvData data =
        parse_csv_text("a,b,c,d,x_ns\n0.25,250,250000,250000000,1\n0.5,999,999999,999999999,2\n");
    EXPECT_EQ(guess_fraction_unit(data, 0), CsvFractionUnit::Seconds);
    EXPECT_EQ(guess_fraction_unit(data, 1), CsvFractionUnit::Milliseconds);
    EXPECT_EQ(guess_fraction_unit(data, 2), CsvFractionUnit::Microseconds);
    EXPECT_EQ(guess_fraction_unit(data, 3), CsvFractionUnit::Nanoseconds);
    EXPECT_EQ(guess_fraction_unit(data, 4), CsvFractionUnit::Nanoseconds) << "by its name";

    using enum CsvFractionUnit;
    EXPECT_EQ(seconds_fraction_formula(data, {1, 0, Seconds}), "b + a");
    EXPECT_EQ(seconds_fraction_formula(data, {1, 2, Milliseconds}), "b + c / 1e3");
    EXPECT_EQ(seconds_fraction_formula(data, {1, 2, Microseconds}), "b + c / 1e6");
    EXPECT_EQ(seconds_fraction_formula(data, {1, 2, Nanoseconds}), "b + c / 1e9");
}
