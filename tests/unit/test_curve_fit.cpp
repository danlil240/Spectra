// Least-squares fits (math/curve_fit.hpp).  The expected numbers are those of numpy:
// polyfit(x, y, degree, cov=True) for the line and the polynomials, a Gauss-Newton
// iteration with linalg.lstsq to the last digit for the others; standard errors
// sqrt(diag(inv(J^T J) * SSE / (n - p))).

#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "math/curve_fit.hpp"

using namespace spectra;

namespace
{

constexpr double GAP = std::numeric_limits<double>::quiet_NaN();

// 60 samples at uneven x from 0.2 to 18, `noise` times a value between -1 and 1 added.
template <typename F>
FitData samples(F&& f, double noise)
{
    FitData d;
    for (int i = 0; i < 60; ++i)
    {
        const double x = 0.3 * i + 0.1 * std::sin(5.0 * i) + 0.2;
        d.x.push_back(x);
        d.y.push_back(f(x) + noise * std::sin(12.9898 * i * i));
    }
    return d;
}

FitSettings with(FitModel model, int degree = 2)
{
    FitSettings s;
    s.model  = model;
    s.degree = degree;
    return s;
}

FitSettings with_formula(const std::string& formula, std::vector<double> start = {})
{
    FitSettings s;
    s.model   = FitModel::Formula;
    s.formula = formula;
    s.start   = std::move(start);
    return s;
}

struct Expected
{
    std::vector<double> values;
    std::vector<double> errors;
    double              r_squared;
    double              rmse;
};

void expect_fit(const FitResult& r, const Expected& e)
{
    ASSERT_TRUE(r.ok()) << r.problem;
    ASSERT_EQ(r.parameters.size(), e.values.size());
    for (std::size_t i = 0; i < e.values.size(); ++i)
    {
        // To a millionth of the standard error.
        EXPECT_NEAR(r.parameters[i].value, e.values[i], 1e-6 * e.errors[i]) << r.parameters[i].name;
        EXPECT_NEAR(r.parameters[i].error, e.errors[i], 1e-6 * e.errors[i]) << r.parameters[i].name;
    }
    EXPECT_NEAR(r.r_squared, e.r_squared, 1e-10);
    EXPECT_NEAR(r.rmse, e.rmse, 1e-9 * e.rmse);
}

double sine(double x)
{
    return 1.5 * std::sin(2.0 * std::numbers::pi * 0.7 * x + 0.4) + 10.0;
}

}   // namespace

TEST(CurveFit, LineAndPolynomialsAreThoseOfNumpy)
{
    const auto line =
        fit_curve(samples([](double x) { return 2.5 * x - 1.2; }, 0.3), with(FitModel::Line));
    expect_fit(line,
               {{2.4959773552439337, -1.1585871105526484},
                {0.005631164241177075, 0.05877171469936733},
                0.9997048689466982,
                0.22296943465214625});
    EXPECT_EQ(line.form, "y = a\xC2\xB7x + b");
    EXPECT_EQ(line.points, 60u);
    EXPECT_EQ(line.x_origin, 0.0);

    expect_fit(
        fit_curve(samples([](double x) { return ((0.02 * x - 0.5) * x + 2.0) * x + 1.0; }, 0.3),
                  with(FitModel::Polynomial, 3)),
        {{0.019808882135626576, -0.4937623132517107, 1.9393482619798086, 1.156320594924008},
         {0.0002657143139135758, 0.007313656856579078, 0.0570284427029847, 0.11956890776214564},
         0.998862078331756,
         0.22049745237041923});
    expect_fit(
        fit_curve(
            samples([](double x)
                    { return ((((0.0003 * x - 0.01) * x + 0.1) * x - 0.3) * x + 2.0) * x + 1.0; },
                    0.3),
            with(FitModel::Polynomial, 5)),
        {{0.00029671898598642387,
          -0.009952137732891489,
          0.10105780290317051,
          -0.31986142901818915,
          2.067934336031173,
          1.025590005948064},
         {1.2805757937343498e-05,
          0.000581768488926754,
          0.00954576647621408,
          0.06815636645393343,
          0.1994868539053501,
          0.1796786890897703},
         0.9993856428799086,
         0.2144628651779496});
}

// The same samples at dates of 2027: the equation counts from the first one, and no
// digit is lost.
TEST(CurveFit, DatesAreAsExactAsSmallNumbers)
{
    FitData d  = samples([](double x) { return ((0.02 * x - 0.5) * x + 2.0) * x + 1.0; }, 0.3);
    d.x_offset = 1.8e9;
    d.dates    = true;
    const Expected e{
        {0.019808882135626576, -0.4937623132517107, 1.9393482619798086, 1.156320594924008},
        {0.0002657143139135758, 0.007313656856579078, 0.0570284427029847, 0.11956890776214564},
        0.998862078331756,
        0.22049745237041923};
    const auto r = fit_curve(d, with(FitModel::Polynomial, 3));
    expect_fit(r, e);
    EXPECT_EQ(r.x_origin, 1.8e9);
    EXPECT_EQ(r.form, "y = a\xC2\xB7t\xC2\xB3 + b\xC2\xB7t\xC2\xB2 + c\xC2\xB7t + d");
    EXPECT_NEAR(r.at(10.0),
                19.808882135626576 - 49.37623132517107 + 19.393482619798086 + 1.156320594924008,
                1e-9);
    EXPECT_EQ(fit_equation(r, with(FitModel::Polynomial, 3), 4),
              "y = 0.01981\xC2\xB7t\xC2\xB3 - 0.4938\xC2\xB7t\xC2\xB2 + 1.939\xC2\xB7t + 1.156");

    // Without an offset: x itself is near 1.8e9, known to 2e-7.
    FitData whole = d;
    for (double& x : whole.x)
        x += 1.8e9;
    whole.x_offset = 0.0;
    whole.dates    = false;
    const auto w   = fit_curve(whole, with(FitModel::Polynomial, 3));
    ASSERT_TRUE(w.ok()) << w.problem;
    EXPECT_EQ(w.x_origin, 1.8e9);
    for (std::size_t i = 0; i < e.values.size(); ++i)
        EXPECT_NEAR(w.parameters[i].value, e.values[i], 1e-3 * e.errors[i]);
    EXPECT_NEAR(w.at(1.8e9 + 10.0), r.at(10.0), 1e-6);
}

TEST(CurveFit, ExponentialPowerAndSineFindTheirStart)
{
    expect_fit(fit_curve(samples([](double x) { return 5.0 * std::exp(-x / 3.0) + 1.0; }, 0.1),
                         with(FitModel::Exponential)),
               {{5.042266896327226, -0.332709745130872, 0.9932003065566973},
                {0.04894302083500872, 0.00618414521986241, 0.01640529788237221},
                0.9960658361884028,
                0.07390842405031083});
    expect_fit(fit_curve(samples([](double x) { return 3.0 * std::pow(x, -0.6); }, 0.1),
                         with(FitModel::Power)),
               {{3.010827186317423, -0.6005087442848768},
                {0.017770056562766506, 0.004140082035115575},
                0.9960601362584125,
                0.0743961791472388});
    const auto s = fit_curve(samples(sine, 0.3), with(FitModel::Sine));
    expect_fit(
        s,
        {{1.4980030196570113, 0.7014798046231892, 0.33709655443596653, 10.016248005607798},
         {0.041663301052843965, 0.0008473965211634928, 0.05738844964593782, 0.0302435627853257},
         0.9585247452478243,
         0.21656652901259818});
    EXPECT_NEAR(s.per_period, 1.0 / 0.7014798046231892, 1e-9);
}

TEST(CurveFit, AFormulaWithNamesToLookFor)
{
    const auto d =
        samples([](double x) { return 5.0 * std::exp(-x / 3.0) * std::cos(2.0 * x); }, 0.1);
    const auto f = with_formula("a * exp(-x / tau) * cos(w * x)", {1.0, 1.0, 1.8});
    const auto r = fit_curve(d, f);
    expect_fit(r,
               {{5.092083491239031, 2.8894610556981277, 2.005837200714364},
                {0.06398841010006319, 0.050252209587716486, 0.0049707499233633},
                0.9956274375820018,
                0.07119153172534035});
    EXPECT_EQ(r.parameters[1].name, "tau");
    EXPECT_EQ(fit_equation(r, f, 3),
              "y = a * exp(-x / tau) * cos(w * x), a = 5.09, tau = 2.89, w = 2.01");

    std::string error;
    EXPECT_EQ(fit_formula_parameters("k * x + d", error), (std::vector<std::string>{"k", "d"}));
    EXPECT_EQ(error, "");
    for (const char* bad : {"", "a * x +", "2 * x", "a + b", "a * y", "mean(x, 2) * a"})
    {
        EXPECT_TRUE(fit_formula_parameters(bad, error).empty()) << bad;
        EXPECT_NE(error, "") << bad;
    }
}

// Every curve, taken without noise, is found again, also turned over, far from 0 and
// at fast and slow rates.
TEST(CurveFit, ExactCurvesAreFoundAgain)
{
    const auto close = [](const FitData& d, const FitSettings& s)
    {
        const auto r = fit_curve(d, s);
        ASSERT_TRUE(r.ok()) << r.problem;
        EXPECT_GT(r.r_squared, 1.0 - 1e-12) << r.form;
        for (std::size_t i = 0; i < d.x.size(); ++i)
            ASSERT_NEAR(r.at(d.x[i]), d.y[i], 1e-7) << r.form << " " << i;
    };
    for (const double rate : {-8.0, -0.05, 0.05, 0.9})
        for (const double height : {2.0, -2.0})
        {
            auto d =
                samples([&](double x)
                        { return height * std::exp(rate * (rate > 0.0 ? x - 18.0 : x)) - 40.0; },
                        0.0);
            close(d, with(FitModel::Exponential));
            d.x_offset = 1.8e9;
            close(d, with(FitModel::Exponential));
        }
    for (const double exponent : {-3.0, -0.4, 0.3, 2.2, 6.0})
        close(samples([&](double x) { return -1.5 * std::pow(x / 5.0, exponent); }, 0.0),
              with(FitModel::Power));
    for (const double hz : {0.03, 0.055, 0.2, 1.1, 1.4})
        close(samples([&](double x)
                      { return 3.0 + 2.0 * std::sin(6.283185307179586 * hz * x - 1.0); },
                      0.0),
              with(FitModel::Sine));
}

TEST(CurveFit, LeavesOutWhatHasNoValue)
{
    FitData d;
    for (int i = 0; i < 30; ++i)
    {
        d.x.push_back(i % 9 == 4 ? GAP : i - 5.0);
        d.y.push_back(i % 7 == 3 ? GAP : 3.0 * (i - 5.0) + 2.0);
    }
    const auto r = fit_curve(d, with(FitModel::Line));
    ASSERT_TRUE(r.ok()) << r.problem;
    EXPECT_EQ(r.points, 23u);
    EXPECT_EQ(r.left_out, 7u);
    EXPECT_NEAR(r.parameters[0].value, 3.0, 1e-12);
    EXPECT_EQ(r.x_min, -5.0);
    EXPECT_EQ(r.x_max, 24.0);

    // A power has no value for x <= 0: those samples say nothing about it.
    for (std::size_t i = 0; i < d.x.size(); ++i)
        d.y[i] = d.x[i] > 0.0 ? 2.0 * std::sqrt(d.x[i]) : 1.0;
    const auto p = fit_curve(d, with(FitModel::Power));
    ASSERT_TRUE(p.ok()) << p.problem;
    EXPECT_NEAR(p.parameters[1].value, 0.5, 1e-9);
    EXPECT_EQ(p.points + p.left_out, 30u);
    EXPECT_GT(p.x_min, 0.0);
}

// No numbers rather than wrong ones.
TEST(CurveFit, SaysWhenThereIsNoFit)
{
    const auto problem = [](const FitData& d, const FitSettings& s)
    {
        const auto r = fit_curve(d, s);
        EXPECT_FALSE(r.ok());
        EXPECT_TRUE(r.parameters.empty() || !r.problem.empty());
        return r.problem;
    };
    EXPECT_EQ(problem({}, with(FitModel::Line)), "There are no samples here");
    EXPECT_EQ(problem({{1.0, 2.0}, {GAP, GAP}}, with(FitModel::Line)), "There are no samples here");
    EXPECT_EQ(problem({{1.0}, {1.0}}, with(FitModel::Line)),
              "Too few samples (1): this curve needs 2");
    EXPECT_EQ(problem({{2.0, 2.0, 2.0}, {1.0, 2.0, 3.0}}, with(FitModel::Line)),
              "The samples have fewer than 2 different x");
    const auto line = samples([](double x) { return 2.0 * x; }, 0.0);
    const auto flat = samples([](double) { return 3.0; }, 0.0);
    EXPECT_FALSE(problem(line, with(FitModel::Exponential)).empty());
    EXPECT_FALSE(problem(flat, with(FitModel::Exponential)).empty());
    EXPECT_FALSE(problem(flat, with(FitModel::Sine)).empty());
    // a and b do the same.
    EXPECT_FALSE(problem(line, with_formula("(a + b) * x")).empty());
    EXPECT_FALSE(problem(line, with_formula("log(a - 1000 - x)")).empty());
    // Steps: the search ends where no small change helps, which is no minimum.
    const auto wave = samples([](double x) { return std::sin(3.0 * x); }, 0.3);
    for (const double start : {0.7, 1.0, 1.3})
    {
        EXPECT_FALSE(problem(wave, with_formula("a * floor(x * f) + c", {1.0, start, 1.0})).empty())
            << start;
    }
    FitData dates  = line;
    dates.x_offset = 1.8e9;
    dates.dates    = true;
    EXPECT_FALSE(problem(dates, with(FitModel::Power)).empty());

    // A constant is a line, but R² says nothing about one.
    const auto r = fit_curve(flat, with(FitModel::Line));
    ASSERT_TRUE(r.ok()) << r.problem;
    EXPECT_TRUE(std::isnan(r.r_squared));
    EXPECT_NEAR(r.parameters[0].value, 0.0, 1e-15);
    // As many samples as parameters: the curve goes through them, without errors.
    const auto two = fit_curve({{1.0, 3.0}, {1.0, 5.0}}, with(FitModel::Line));
    ASSERT_TRUE(two.ok()) << two.problem;
    EXPECT_NEAR(two.parameters[0].value, 2.0, 1e-12);
    EXPECT_TRUE(std::isnan(two.parameters[0].error));
}

// A sine of many periods in many samples: the spectrum sees only a part of them at a
// time.
TEST(CurveFit, LongSeries)
{
    FitData fast;
    FitData slow;
    for (int i = 0; i < 400000; ++i)
    {
        const double x = i * 1e-3;
        fast.x.push_back(x);
        fast.y.push_back(std::sin(6.283185307179586 * 51.37 * x) + 0.2 * std::sin(12.9898 * i * i));
    }
    slow = fast;
    for (std::size_t i = 0; i < slow.x.size(); ++i)
        slow.y[i] = std::sin(6.283185307179586 * 0.004 * slow.x[i] + 1.0);
    const auto f = fit_curve(fast, with(FitModel::Sine));
    ASSERT_TRUE(f.ok()) << f.problem;
    EXPECT_NEAR(f.parameters[0].value, 1.0, 1e-2);
    EXPECT_NEAR(f.parameters[1].value, 51.37, 1e-5);
    const auto s = fit_curve(slow, with(FitModel::Sine));
    ASSERT_TRUE(s.ok()) << s.problem;
    EXPECT_NEAR(s.parameters[1].value, 0.004, 1e-9);

    const std::atomic<bool> stop = true;
    EXPECT_EQ(fit_curve(fast, with(FitModel::Sine), &stop).problem, "Stopped");
}
