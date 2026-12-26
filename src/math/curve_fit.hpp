#pragma once

// curve_fit.hpp — least-squares fits of a curve to samples: a line, polynomials,
// an exponential, a power, a sine and a formula with parameters.
//
// Lines and polynomials are solved by a QR decomposition on x shifted and scaled
// to -1 ... 1, so that dates (x near 1.8e9) lose nothing.  The others are found by
// the Levenberg-Marquardt method from start values that are searched for.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace spectra
{

enum class FitModel : uint8_t
{
    Line,          // a·x + b
    Polynomial,    // of degree 2 to 5
    Exponential,   // a·e^(b·x) + c
    Power,         // a·x^b, x above 0
    Sine,          // a·sin(2π·f·x + p) + c
    Formula,       // names other than x are the parameters
};

struct FitSettings
{
    FitModel    model  = FitModel::Line;
    int         degree = 2;   // of the polynomial
    std::string formula;      // as in Custom Formula: "a * exp(-x / tau) + c"
    // Where the search for the parameters of the formula starts, in the order of
    // fit_formula_parameters().  Those left out start at 1.
    std::vector<double> start{};

    bool operator==(const FitSettings&) const = default;
};

struct FitData
{
    std::vector<double> x;   // the real one is x_offset + x[i]
    std::vector<double> y;
    double              x_offset = 0.0;
    // x is a date: the equation counts seconds from the first sample.
    bool dates = false;
};

struct FitParameter
{
    std::string name;
    double      value = 0.0;
    double      error = 0.0;   // standard error; NaN when there are no samples to spare
};

struct FitResult
{
    std::string problem;   // why there is no fit; empty when there is one

    std::string               form;   // "y = a·x + b"
    std::vector<FitParameter> parameters;
    // The x of the equation is the real one minus this: 0 unless x is a date or
    // far from 0 for its range.
    double x_origin = 0.0;
    // What the equation calls it: "t" when it is counted from there, else "x", and in a
    // formula the name that the formula has.
    std::string x_name = "x";

    std::size_t points     = 0;     // that were used
    std::size_t left_out   = 0;     // without a value, or x <= 0 for a power
    double      r_squared  = 0.0;   // 1 - squares of the residuals / squares around the mean
    double      rmse       = 0.0;   // root of the mean square of the residuals
    double      x_min      = 0.0;   // of the points, relative to FitData::x_offset
    double      x_max      = 0.0;
    double      per_period = 0.0;   // of a sine: its period, else 0

    [[nodiscard]] bool ok() const { return problem.empty() && curve; }
    // The curve at `x`, relative to FitData::x_offset.
    [[nodiscard]] double at(double x) const { return curve->at(x); }

    struct Curve
    {
        virtual ~Curve()                                = default;
        [[nodiscard]] virtual double at(double x) const = 0;
    };
    std::shared_ptr<const Curve> curve;
};

// Fits.  It can run in another thread: when `stop` becomes true it returns soon,
// with a problem.
FitResult fit_curve(const FitData&           data,
                    const FitSettings&       settings,
                    const std::atomic<bool>* stop = nullptr);

// The names in a formula that a fit looks for, in the order they are written.
// Nothing, with the reason in `error`, when it is not one to fit.
std::vector<std::string> fit_formula_parameters(const std::string& formula, std::string& error);

// "y = 2.5·x - 1.2", with `digits` significant digits.
std::string fit_equation(const FitResult& result, const FitSettings& settings, int digits);

}   // namespace spectra
