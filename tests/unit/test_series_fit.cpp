// Fit...: the curve of a fit as a series, its residuals, and the dialog without its
// window (ui/commands/series_fit.hpp, ui/overlay/fit_dialog.hpp).

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <thread>
#include <vector>

#include "core/stored_samples.hpp"
#include "core/time_zone.hpp"
#include "ui/commands/series_fit.hpp"
#include "ui/commands/undo_manager.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include "ui/overlay/fit_dialog.hpp"
    #include "ui/settings/settings_store.hpp"
#endif

using namespace spectra;

namespace
{

constexpr double GAP = std::numeric_limits<double>::quiet_NaN();
const char*      DOT = " \xC2\xB7 ";

// y = 2 x + 1, with a gap at sample 3, at `count` seconds from `start`.
struct Plot
{
    Figure      figure;
    Axes*       axes = nullptr;
    LineSeries* line = nullptr;

    explicit Plot(double start = 0.0, int count = 20)
    {
        axes = &figure.subplot(1, 1, 1);
        std::vector<double> x;
        std::vector<double> y;
        for (int i = 0; i < count; ++i)
        {
            x.push_back(start + i);
            y.push_back(i == 3 ? GAP : 2.0 * i + 1.0);
        }
        line = &axes->line(x, y);
        line->label("speed");
        axes->ylabel("m/s");
    }
};

FitResult fit(const Series&                series,
              const FitSettings&           settings,
              bool                         dates = false,
              const std::optional<XRange>& range = std::nullopt)
{
    return fit_curve(fit_data(*fit_source(series), dates, range), settings);
}

double x_of(const Series& s, std::size_t i)
{
    return detail::stored_x(s)[i] + s.x_offset();
}
double y_of(const Series& s, std::size_t i)
{
    return detail::stored_y(s)[i] + s.y_offset();
}

}   // namespace

TEST(SeriesFit, AddsTheCurveAndTheResidualsInOneStep)
{
    Plot        p;
    UndoManager undo;
    const auto  r = fit(*p.line, {});
    ASSERT_TRUE(r.ok()) << r.problem;
    EXPECT_EQ(r.points, 19u);

    const auto made =
        add_fit(&undo, p.figure, *p.axes, *p.line, r, {}, std::nullopt, /*residuals=*/true);
    ASSERT_NE(made.curve, nullptr);
    ASSERT_NE(made.residuals, nullptr);
    EXPECT_EQ(made.curve->label(), std::string("speed") + DOT + "fit: y = 2\xC2\xB7x + 1");
    EXPECT_NE(made.curve->auto_color_index(), p.line->auto_color_index());
    const auto n = detail::stored_x(*made.curve).size();
    ASSERT_GT(n, 100u);
    EXPECT_NEAR(x_of(*made.curve, 0), 0.0, 1e-12);
    EXPECT_NEAR(x_of(*made.curve, n - 1), 19.0, 1e-12);
    for (std::size_t i = 0; i < n; ++i)
        ASSERT_NEAR(y_of(*made.curve, i), 2.0 * x_of(*made.curve, i) + 1.0, 1e-9);

    ASSERT_EQ(made.residuals->series().size(), 1u);
    const Series& rest = *made.residuals->series().front();
    EXPECT_EQ(rest.label(), std::string("speed") + DOT + "residuals");
    ASSERT_EQ(detail::stored_y(rest).size(), 20u);
    EXPECT_TRUE(std::isnan(y_of(rest, 3)));
    EXPECT_NEAR(y_of(rest, 19), 0.0, 1e-12);
    EXPECT_EQ(made.residuals->ylabel(), "m/s");

    EXPECT_EQ(undo.undo_description(), "Fit speed");
    ASSERT_TRUE(undo.undo());
    EXPECT_EQ(p.figure.axes().size(), 1u);
    EXPECT_EQ(p.figure.axes().front()->series().size(), 1u);
    EXPECT_FALSE(undo.can_undo());
    ASSERT_TRUE(undo.redo());
    EXPECT_EQ(p.figure.axes().size(), 2u);
    EXPECT_EQ(p.figure.axes().front()->series().size(), 2u);
}

TEST(SeriesFit, DatesAndTheRightYAxis)
{
    Plot                p(1.8e9);
    Axes&               right = p.axes->twinx();
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i < 50; ++i)
    {
        x.push_back(1.8e9 + 0.25 * i);
        y.push_back(1e6 + 3.0 * i);
    }
    LineSeries& load = right.line(x, y);
    load.label("load");
    p.axes->xaxis_datetime(true);

    const auto r = fit(load, {}, true);
    ASSERT_TRUE(r.ok()) << r.problem;
    EXPECT_EQ(r.x_origin, 1.8e9);
    EXPECT_NEAR(r.parameters[0].value, 12.0, 1e-9);
    EXPECT_NEAR(r.parameters[1].value, 1e6, 1e-6);
    EXPECT_EQ(fit_origin_text(r, true), "t = seconds since 2027-01-15 08:00:00");
    EXPECT_EQ(fit_origin_text(r, false), "t counted from 1800000000");
    EXPECT_NE(fit_text(load, r, {}, true).find("t = seconds since 2027-01-15"), std::string::npos);
    // In the time zone that the axis shows, which it names.
    const TimeZone* const zone = TimeZone::find("+02:00");
    EXPECT_EQ(fit_origin_text(r, true, zone), "t = seconds since 2027-01-15 10:00:00 UTC+2");
    EXPECT_EQ(fit_origin_text(r, true, TimeZone::find("UTC")),
              "t = seconds since 2027-01-15 08:00:00 UTC");
    EXPECT_NE(fit_text(load, r, {}, true, zone).find("10:00:00 UTC+2\n"), std::string::npos);

    const auto made = add_fit(nullptr, p.figure, right, load, r, {}, std::nullopt, true);
    ASSERT_NE(made.curve, nullptr);
    EXPECT_EQ(right.series().back().get(), made.curve);
    EXPECT_EQ(p.axes->series().size(), 1u);
    const auto n = detail::stored_x(*made.curve).size();
    EXPECT_NEAR(x_of(*made.curve, n - 1), 1.8e9 + 12.25, 1e-6);
    EXPECT_NEAR(y_of(*made.curve, n - 1), 1e6 + 147.0, 1e-6);
    ASSERT_NE(made.residuals, nullptr);
    EXPECT_TRUE(made.residuals->xaxis_datetime());
    const Series& rest = *made.residuals->series().front();
    EXPECT_NEAR(x_of(rest, 49), 1.8e9 + 12.25, 1e-6);
    EXPECT_NEAR(y_of(rest, 49), 0.0, 1e-6);
}

TEST(SeriesFit, OnlyTheSamplesInTheRange)
{
    Plot                p(1000.0);
    std::vector<double> y;
    for (int i = 0; i < 20; ++i)
        y.push_back(i < 10 ? i : 100.0 - i);
    p.line->set_y(y);
    const XRange range{1000.0, 1009.0};
    const auto   r = fit(*p.line, {}, false, range);
    ASSERT_TRUE(r.ok()) << r.problem;
    EXPECT_EQ(r.points, 10u);
    EXPECT_NEAR(r.parameters[0].value, 1.0, 1e-9);
    EXPECT_EQ(fit_origin_text(r, false), "");   // x itself
    const auto made = add_fit(nullptr, p.figure, *p.axes, *p.line, r, {}, range, true);
    ASSERT_NE(made.residuals, nullptr);
    EXPECT_EQ(detail::stored_x(*made.residuals->series().front()).size(), 10u);
    EXPECT_NEAR(x_of(*made.curve, detail::stored_x(*made.curve).size() - 1), 1009.0, 1e-9);
}

// The line between the points of the curve is the curve, also where it is steep.
TEST(SeriesFit, TheCurveHasPointsWhereItBends)
{
    Figure              f;
    Axes&               ax = f.subplot(1, 1, 1);
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i < 4000; ++i)
    {
        x.push_back(0.005 * i + 0.005);
        y.push_back(3.0 * std::exp(-x.back() / 0.02) + 1.0);
    }
    const auto& line = ax.line(x, y);
    FitSettings s;
    s.model      = FitModel::Exponential;
    const auto r = fit(line, s);
    ASSERT_TRUE(r.ok()) << r.problem;
    const auto   at   = fit_curve_x(r, false);
    const double tall = r.at(at.front()) - r.at(at.back());
    ASSERT_LT(at.size(), 5000u);
    for (std::size_t i = 0; i + 1 < at.size(); ++i)
    {
        const double middle = 0.5 * (at[i] + at[i + 1]);
        ASSERT_NEAR(r.at(middle), 0.5 * (r.at(at[i]) + r.at(at[i + 1])), 2e-3 * tall) << at[i];
    }
    // As many for each decade on a logarithmic axis.
    const auto log = fit_curve_x(r, true);
    EXPECT_LT(log[1] / log[0], 1.05);
}

#ifdef SPECTRA_USE_IMGUI

namespace
{

// The fit of what the dialog has chosen.
const FitResult* wait_for(FitDialog& dialog)
{
    for (int i = 0; i < 2000; ++i)
    {
        dialog.update(100.0 * i);
        if (dialog.result() && !dialog.wants_frames())
            return dialog.result();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return nullptr;
}

}   // namespace

TEST(FitDialog, FitsWhatIsChosenAndAddsIt)
{
    Plot                       p;
    UndoManager                undo;
    std::optional<CursorRange> cursors;
    std::string                copied;
    FitDialog                  dialog;
    dialog.set_host({[&]() { return &p.figure; },
                     [&](const Figure&) { return cursors; },
                     [&](const std::string&, const std::string& text) { copied = text; },
                     &undo});
    dialog.open(p.line);
    EXPECT_FALSE(dialog.apply());   // nothing is computed yet
    const FitResult* r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    ASSERT_TRUE(r->ok()) << r->problem;
    EXPECT_EQ(r->points, 19u);

    // Other samples.
    cursors = CursorRange{{5.0, 9.0}, {p.axes}};
    dialog.set_range(FitDialog::Range::Cursors);
    r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->points, 5u);
    p.axes->xlim(10.0, 12.0);
    dialog.set_range(FitDialog::Range::Visible);
    r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->points, 3u);

    // A formula, and one that is none.
    dialog.set_range(FitDialog::Range::All);
    FitSettings own;
    own.model   = FitModel::Formula;
    own.formula = "k * x + d";
    dialog.set_settings(own);
    r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    ASSERT_TRUE(r->ok()) << r->problem;
    EXPECT_NEAR(r->parameters[0].value, 2.0, 1e-9);
    EXPECT_TRUE(dialog.apply());
    ASSERT_EQ(p.axes->series().size(), 2u);
    EXPECT_NE(copied.find("k = 2"), std::string::npos);
    EXPECT_TRUE(undo.can_undo());

    own.formula = "k * z";
    dialog.set_settings(own);
    r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    EXPECT_FALSE(r->ok());
    EXPECT_FALSE(dialog.apply());
    EXPECT_EQ(p.axes->series().size(), 2u);
}

// Enter right after a letter that breaks the formula: the fit is still that of the formula
// before, which is not the one in the field.
TEST(FitDialog, ABrokenFormulaAddsNothing)
{
    Plot                        p;
    ui::settings::SettingsStore store;
    FitDialog                   dialog;
    dialog.set_host({[&]() { return &p.figure; }, nullptr, nullptr, nullptr});
    dialog.set_settings_store(&store);
    dialog.open(p.line);
    dialog.choose_model(FitModel::Formula);
    dialog.set_formula("a * x");
    const FitResult* r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    ASSERT_TRUE(r->ok()) << r->problem;
    const size_t curves = p.figure.axes()[0]->series().size();
    for (const char* broken : {"a * x +", "2 * x", ""})
    {
        SCOPED_TRACE(broken);
        dialog.set_formula(broken);
        EXPECT_FALSE(dialog.apply());
    }
    EXPECT_EQ(p.figure.axes()[0]->series().size(), curves);
    EXPECT_TRUE(store.data().fit_formulas.empty());
    dialog.set_formula("a * x");
    EXPECT_TRUE(dialog.apply());
}

// Own formulas with which a curve was added come back after a restart.
TEST(FitDialog, RemembersTheFormulasOfAddedCurves)
{
    Plot                        p;
    ui::settings::SettingsStore store;
    int                         saved = 0;
    store.set_on_change([&]() { ++saved; });
    const auto& kept = store.data().fit_formulas;
    {
        FitDialog dialog;
        dialog.set_host({[&]() { return &p.figure; }, nullptr, nullptr, nullptr});
        dialog.set_settings_store(&store);
        dialog.open(p.line);
        dialog.choose_model(FitModel::Formula);
        EXPECT_EQ(dialog.settings().formula, "");   // nothing to offer yet
        for (const char* formula : {"k * x + d", "a * x + b"})
        {
            dialog.set_formula(formula);
            const FitResult* r = wait_for(dialog);
            ASSERT_NE(r, nullptr);
            ASSERT_TRUE(r->ok()) << r->problem;
            ASSERT_TRUE(dialog.apply());
        }
        EXPECT_EQ(kept, (std::vector<std::string>{"a * x + b", "k * x + d"}));
        EXPECT_EQ(saved, 2);
        // Typed only, and a curve of another kind: not kept.
        dialog.set_formula("a * x");
        dialog.choose_model(FitModel::Line);
        ASSERT_NE(wait_for(dialog), nullptr);
        ASSERT_TRUE(dialog.apply());
        EXPECT_EQ(kept.size(), 2u);
    }

    FitDialog dialog;   // of the next session
    dialog.set_host({[&]() { return &p.figure; }, nullptr, nullptr, nullptr});
    dialog.set_settings_store(&store);
    dialog.open(p.line);
    EXPECT_EQ(dialog.settings().formula, "");
    dialog.choose_model(FitModel::Formula);
    EXPECT_EQ(dialog.settings().formula, "a * x + b");
    const FitResult* r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->parameters.size(), 2u);
    // Only the first time: a field that was cleared stays empty.
    dialog.set_formula("");
    dialog.choose_model(FitModel::Line);
    dialog.choose_model(FitModel::Formula);
    EXPECT_EQ(dialog.settings().formula, "");
}

TEST(FitDialog, FollowsALiveSeriesAndLosesARemovedOne)
{
    Plot      p;
    FitDialog dialog;
    Figure*   shown = &p.figure;
    dialog.set_host({[&]() { return shown; }, nullptr, nullptr, nullptr});
    dialog.open(p.line);
    ASSERT_NE(wait_for(dialog), nullptr);
    p.line->append(20.0f, 41.0f);
    const FitResult* r = wait_for(dialog);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->points, 20u);

    p.axes->clear_series();
    dialog.update(1e9);
    EXPECT_EQ(dialog.result(), nullptr);
    EXPECT_FALSE(dialog.apply());
    shown = nullptr;
    dialog.update(2e9);
    EXPECT_FALSE(dialog.apply());
    dialog.close();
    EXPECT_FALSE(dialog.wants_frames());
}

#endif
