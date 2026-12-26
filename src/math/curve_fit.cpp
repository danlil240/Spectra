#include "math/curve_fit.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <complex>
#include <format>
#include <functional>
#include <limits>
#include <numbers>
#include <utility>

#include "data/running_window.hpp"
#include "math/expression_engine.hpp"

namespace spectra
{

namespace
{

constexpr double      kNaN   = std::numeric_limits<double>::quiet_NaN();
constexpr double      TWO_PI = 2.0 * std::numbers::pi;
constexpr const char* DOT    = "\xC2\xB7";   // U+00B7 middle dot

constexpr std::size_t MOST_PARAMETERS = 12;

// ─── Least squares ───────────────────────────────────────────────────────────

// The QR decomposition of a matrix with any number of rows, of which a block is in
// memory at a time.  A row has the coefficients of the unknowns and the value they
// should give.
class RowQr
{
   public:
    explicit RowQr(std::size_t unknowns)
        : p_(unknowns), cols_(unknowns + 1), rows_(cols_ + BLOCK), m_(cols_ * rows_, 0.0)
    {
        assert(unknowns <= MOST_PARAMETERS);
    }

    // The next row: `coefficients` has as many as there are unknowns.
    void add(const double* coefficients, double value)
    {
        const std::size_t row = cols_ + filled_;
        for (std::size_t j = 0; j < p_; ++j)
            m_[j * rows_ + row] = coefficients[j];
        m_[p_ * rows_ + row] = value;
        if (++filled_ == BLOCK)
            reduce();
    }

    void reduce()
    {
        // Householder reflections; what is above the block is a triangle already.
        for (std::size_t j = 0; j < cols_ && filled_ > 0; ++j)
        {
            double* const v     = &m_[j * rows_ + cols_];
            double&       alpha = m_[j * rows_ + j];
            double        below = 0.0;
            for (std::size_t i = 0; i < filled_; ++i)
                below += v[i] * v[i];
            if (below == 0.0)
                continue;
            const double length = std::sqrt(alpha * alpha + below);
            const double beta   = alpha >= 0.0 ? -length : length;
            const double head   = alpha - beta;
            const double scale  = 2.0 / (head * head + below);
            alpha               = beta;
            for (std::size_t k = j + 1; k < cols_; ++k)
            {
                double* const w   = &m_[k * rows_ + cols_];
                double&       top = m_[k * rows_ + j];
                double        dot = head * top;
                for (std::size_t i = 0; i < filled_; ++i)
                    dot += v[i] * w[i];
                dot *= scale;
                top -= dot * head;
                for (std::size_t i = 0; i < filled_; ++i)
                    w[i] -= dot * v[i];
            }
        }
        filled_ = 0;
    }

    [[nodiscard]] double r(std::size_t i, std::size_t j) const { return m_[j * rows_ + i]; }
    [[nodiscard]] double rhs(std::size_t i) const { return m_[p_ * rows_ + i]; }
    // Root of the sum of squares that is left.
    [[nodiscard]] double left() const { return std::abs(rhs(p_)); }

    // The length of column j of the matrix.
    [[nodiscard]] double length(std::size_t j) const
    {
        double sum = 0.0;
        for (std::size_t i = 0; i <= j; ++i)
            sum += r(i, j) * r(i, j);
        return std::sqrt(sum);
    }

    // How much of its column the least independent unknown has to itself, 0 to 1.
    [[nodiscard]] double independence() const
    {
        double least = 1.0;
        for (std::size_t j = 0; j < p_; ++j)
        {
            const double all = length(j);
            least            = std::min(least, all > 0.0 ? std::abs(r(j, j)) / all : 0.0);
        }
        return least;
    }

    [[nodiscard]] std::vector<double> solve() const
    {
        std::vector<double> x(p_);
        for (std::size_t i = p_; i-- > 0;)
        {
            double v = rhs(i);
            for (std::size_t j = i + 1; j < p_; ++j)
                v -= r(i, j) * x[j];
            x[i] = v / r(i, i);
        }
        return x;
    }

    // The inverse of R: the covariance of the unknowns is s² times it times its
    // transpose.
    [[nodiscard]] std::vector<double> inverse() const
    {
        std::vector<double> inv(p_ * p_, 0.0);
        for (std::size_t c = 0; c < p_; ++c)
            for (std::size_t i = c + 1; i-- > 0;)
            {
                double v = i == c ? 1.0 : 0.0;
                for (std::size_t j = i + 1; j <= c; ++j)
                    v -= r(i, j) * inv[j * p_ + c];
                inv[i * p_ + c] = v / r(i, i);
            }
        return inv;
    }

   private:
    static constexpr std::size_t BLOCK = 256;

    std::size_t         p_;
    std::size_t         cols_;
    std::size_t         rows_;
    std::vector<double> m_;   // by columns: the triangle, then the block
    std::size_t         filled_ = 0;
};

// The standard errors of what is made of the unknowns: row k of `derivatives` has
// those of result k.
std::vector<double> standard_errors(const RowQr&            qr,
                                    double                  variance,
                                    std::span<const double> derivatives,
                                    std::size_t             unknowns)
{
    const std::vector<double> inv = qr.inverse();
    std::vector<double>       out;
    for (std::size_t k = 0; k * unknowns < derivatives.size(); ++k)
    {
        double sum = 0.0;
        for (std::size_t c = 0; c < unknowns; ++c)
        {
            double v = 0.0;
            for (std::size_t i = 0; i <= c; ++i)
                v += derivatives[k * unknowns + i] * inv[i * unknowns + c];
            sum += v * v;
        }
        out.push_back(std::sqrt(sum * variance));
    }
    return out;
}

std::vector<double> identity(std::size_t n)
{
    std::vector<double> m(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i)
        m[i * n + i] = 1.0;
    return m;
}

// ─── Levenberg-Marquardt ─────────────────────────────────────────────────────

struct Samples
{
    std::span<const double> x;
    std::span<const double> y;
    // Squares that are only the rounding of y.
    double rounding = 0.0;

    [[nodiscard]] std::size_t size() const { return x.size(); }
};

// A curve with parameters.
struct Shape
{
    virtual ~Shape() = default;
    // The value at x, and its derivatives by the parameters when `gradient` is not null.
    virtual double value(const double* parameters, double x, double* gradient) const = 0;
};

bool stopped(const std::atomic<bool>* stop)
{
    return stop && stop->load(std::memory_order_relaxed);
}

double squares(const Shape&               shape,
               const Samples&             samples,
               const std::vector<double>& parameters,
               const std::atomic<bool>*   stop)
{
    double sum = 0.0;
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        const double r = samples.y[i] - shape.value(parameters.data(), samples.x[i], nullptr);
        sum += r * r;
        if (i % 4096 == 0 && (!std::isfinite(sum) || stopped(stop)))
            return kNaN;
    }
    return sum;
}

struct Found
{
    std::vector<double> parameters;
    double              left      = kNaN;   // sum of the squares
    bool                converged = false;
    RowQr               qr{1};
};

Found search(const Shape&             shape,
             const Samples&           samples,
             std::vector<double>      start,
             const std::atomic<bool>* stop,
             int                      most_steps = 100)
{
    const std::size_t p = start.size();
    Found             out;
    out.parameters = std::move(start);
    out.left       = squares(shape, samples, out.parameters, stop);
    if (!std::isfinite(out.left))
        return out;

    std::vector<double> scale(p, 0.0);
    double              damping = 1e-3;
    for (int step = 0; step < most_steps; ++step)
    {
        RowQr                               qr(p);
        std::array<double, MOST_PARAMETERS> gradient{};
        for (std::size_t i = 0; i < samples.size(); ++i)
        {
            const double v = shape.value(out.parameters.data(), samples.x[i], gradient.data());
            qr.add(gradient.data(), samples.y[i] - v);
            if (i % 4096 == 0 && stopped(stop))
                return out;
        }
        qr.reduce();
        // What is left is square to all derivatives: this is the minimum.
        double along = 0.0;
        for (std::size_t i = 0; i < p; ++i)
            along += qr.rhs(i) * qr.rhs(i);
        out.qr            = qr;
        const bool exact  = out.left <= samples.rounding;
        const bool lowest = along <= 1e-18 * out.left;
        if (!std::isfinite(along))
            return out;
        if (exact || lowest)
        {
            out.converged = true;
            return out;
        }

        for (std::size_t j = 0; j < p; ++j)
            scale[j] = std::max(scale[j], qr.length(j));
        bool   better = false;
        double moved  = 0.0;
        while (!better && damping < 1e16)
        {
            RowQr damped(p);
            for (std::size_t i = 0; i < p; ++i)
            {
                std::array<double, MOST_PARAMETERS> row{};
                for (std::size_t j = i; j < p; ++j)
                    row[j] = qr.r(i, j);
                damped.add(row.data(), qr.rhs(i));
            }
            for (std::size_t i = 0; i < p; ++i)
            {
                std::array<double, MOST_PARAMETERS> row{};
                row[i] = std::sqrt(damping) * (scale[i] > 0.0 ? scale[i] : 1.0);
                damped.add(row.data(), 0.0);
            }
            damped.reduce();
            const std::vector<double> change = damped.solve();
            std::vector<double>       next   = out.parameters;
            double                    size   = 0.0;
            moved                            = 0.0;
            for (std::size_t j = 0; j < p; ++j)
            {
                next[j] += change[j];
                moved += change[j] * change[j] * scale[j] * scale[j];
                size += next[j] * next[j] * scale[j] * scale[j];
            }
            const double left = squares(shape, samples, next, stop);
            if (stopped(stop))
                return out;
            better = left < out.left;
            if (better)
            {
                out.parameters = std::move(next);
                out.left       = left;
                damping        = std::max(damping * 0.1, 1e-14);
            }
            else
                damping *= 10.0;
            if (moved <= 1e-26 * size)
                break;
        }
        if (!better)
        {
            // No step goes down any more.  At the minimum that is the rounding, of the
            // curve too when it goes through the samples.
            out.converged = along <= 1e-8 * out.left || out.left <= 1e6 * samples.rounding;
            return out;
        }
    }
    return out;
}

// ─── The samples ─────────────────────────────────────────────────────────────

struct Prepared
{
    std::vector<double> t;   // (x - centre) / half: -1 ... 1
    std::vector<double> y;
    double              centre   = 0.0;   // relative to FitData::x_offset
    double              half     = 1.0;
    double              mean     = 0.0;   // of y
    double              around   = 0.0;   // squares around it
    double              rounding = 0.0;   // squares that are only the rounding of y

    [[nodiscard]] Samples all() const { return {t, y, rounding}; }
};

// At most `most` of them, evenly picked.
Prepared some_of(const Prepared& all, std::size_t most)
{
    if (all.t.size() <= most)
        return all;
    Prepared out = all;
    out.t.resize(most);
    out.y.resize(most);
    for (std::size_t k = 0; k < most; ++k)
    {
        const std::size_t i = k * (all.t.size() - 1) / (most - 1);
        out.t[k]            = all.t[i];
        out.y[k]            = all.y[i];
    }
    return out;
}

// Of a start that a few samples gave the result for all of them.
Found search_all(const Shape&             shape,
                 const Prepared&          all,
                 std::vector<double>      start,
                 const std::atomic<bool>* stop)
{
    constexpr std::size_t FEW = 20000;
    if (all.t.size() > 2 * FEW)
    {
        const Prepared few = some_of(all, FEW);
        start              = search(shape, few.all(), std::move(start), stop).parameters;
    }
    return search(shape, all.all(), std::move(start), stop);
}

std::string number(double v, int digits)
{
    return std::format("{:.{}g}", v, digits);
}

// " + 2.5", " - 1.2"
std::string added(double v, int digits)
{
    return (std::signbit(v) ? " - " : " + ") + number(std::abs(v), digits);
}

const char* power_text(int n)
{
    static constexpr const char* POWERS[] = {"", "", "\xC2\xB2", "\xC2\xB3", "^4", "^5"};
    return POWERS[n];
}

struct Job
{
    const FitData&           data;
    const FitSettings&       settings;
    const std::atomic<bool>* stop;
    Prepared                 all;
    FitResult                result;

    // What is taken from x in the equation, relative to the offset of the data.
    [[nodiscard]] double origin() const { return result.x_origin - data.x_offset; }
    [[nodiscard]] double variance(double left, std::size_t unknowns) const
    {
        const std::size_t n = all.t.size();
        return n > unknowns ? left / static_cast<double>(n - unknowns) : kNaN;
    }
    [[nodiscard]] std::string x_name() const { return result.x_origin == 0.0 ? "x" : "t"; }
    void                      finish(double left)
    {
        const auto n     = static_cast<double>(all.t.size());
        result.rmse      = std::sqrt(left / n);
        result.r_squared = all.around > 0.0 ? 1.0 - left / all.around : kNaN;
    }
};

// ─── Line and polynomial ─────────────────────────────────────────────────────

struct PolynomialCurve final : FitResult::Curve
{
    std::vector<double> c;   // of ((x - centre) / half)^k
    double              centre = 0.0;
    double              half   = 1.0;
    double              level  = 0.0;

    double at(double x) const override
    {
        const double t = (x - centre) / half;
        double       v = 0.0;
        for (std::size_t k = c.size(); k-- > 0;)
            v = v * t + c[k];
        return level + v;
    }
};

void fit_polynomial(Job& job, int degree)
{
    const std::size_t p = static_cast<std::size_t>(degree) + 1;
    const Prepared&   d = job.all;
    if (d.t.size() < p)
    {
        job.result.problem =
            std::format("{} samples are too few: this curve needs {}", d.t.size(), p);
        return;
    }
    RowQr                               qr(p);
    std::array<double, MOST_PARAMETERS> row{};
    row[0] = 1.0;
    for (std::size_t i = 0; i < d.t.size(); ++i)
    {
        for (std::size_t k = 1; k < p; ++k)
            row[k] = row[k - 1] * d.t[i];
        qr.add(row.data(), d.y[i] - d.mean);
        if (i % 4096 == 0 && stopped(job.stop))
            return;
    }
    qr.reduce();
    if (qr.independence() < 1e-11)
    {
        job.result.problem = std::format("The samples have fewer than {} different x", p);
        return;
    }
    auto curve    = std::make_shared<PolynomialCurve>();
    curve->c      = qr.solve();
    curve->centre = d.centre;
    curve->half   = d.half;
    curve->level  = d.mean;

    // The powers of the scaled x written out in those of the x of the equation:
    // ((X - shift) / half)^k.
    const double        shift = d.centre - job.origin();
    std::vector<double> out_of(p * p, 0.0);   // [power of X][k]
    for (std::size_t k = 0; k < p; ++k)
    {
        double choose = 1.0;
        for (std::size_t j = k + 1; j-- > 0;)
        {
            // X^j of (X - shift)^k: k over j times (-shift)^(k - j)
            out_of[j * p + k] = choose * std::pow(-shift, static_cast<double>(k - j))
                                / std::pow(d.half, static_cast<double>(k));
            choose = choose * static_cast<double>(j) / static_cast<double>(k - j + 1);
        }
    }
    const double left  = qr.left() * qr.left();
    const auto   error = standard_errors(qr, job.variance(left, p), out_of, p);
    // The highest power first: a·x² + b·x + c
    for (std::size_t i = 0; i < p; ++i)
    {
        const std::size_t j     = p - 1 - i;
        double            value = j == 0 ? d.mean : 0.0;
        for (std::size_t k = j; k < p; ++k)
            value += out_of[j * p + k] * curve->c[k];
        const std::string name(1, static_cast<char>('a' + i));
        job.result.parameters.push_back({name, value, error[j]});
        job.result.form += (i == 0 ? "y = " : " + ") + name;
        if (j > 0)
            job.result.form += DOT + job.x_name() + power_text(static_cast<int>(j));
    }
    job.result.curve = std::move(curve);
    job.finish(left);
}

// ─── Curves that are searched for ────────────────────────────────────────────

// A curve of a Shape with the parameters found.
struct ShapeCurve final : FitResult::Curve
{
    std::shared_ptr<const Shape> shape;
    std::vector<double>          parameters;
    double                       centre = 0.0;
    double                       half   = 1.0;
    double                       level  = 0.0;

    double at(double x) const override
    {
        return level + shape->value(parameters.data(), (x - centre) / half, nullptr);
    }
};

// Of a·f(t) + c with the best a and c: they and what is left.
struct TwoOf
{
    double a    = 0.0;
    double c    = 0.0;
    double left = std::numeric_limits<double>::infinity();
};
template <typename F>
TwoOf best_scale(const Samples& s, bool with_level, F&& f)
{
    RowQr qr(with_level ? 2 : 1);
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        const std::array<double, 2> row{f(s.x[i]), 1.0};
        if (!std::isfinite(row[0]))
            return {};
        qr.add(row.data(), s.y[i]);
    }
    qr.reduce();
    if (qr.independence() < 1e-9)
        return {};
    const auto x = qr.solve();
    return {x[0], with_level ? x[1] : 0.0, qr.left() * qr.left()};
}

bool take_result(Job& job, const Found& found, const char* what)
{
    if (stopped(job.stop))
        return false;
    if (!found.converged)
        job.result.problem = std::string("The search did not end at one ") + what
                             + ". The samples may not look like it";
    else if (found.qr.independence() < 1e-9)
        job.result.problem = std::string("The samples do not settle on one ") + what
                             + ": very different ones fit as well";
    return job.result.problem.empty();
}

// a·e^(b·(t - side)) + c, the side where it is largest: it never is above a there.
struct ExponentialShape final : Shape
{
    double side = 1.0;

    double value(const double* p, double t, double* gradient) const override
    {
        const double e = std::exp(p[1] * (t - side));
        if (gradient)
        {
            gradient[0] = e;
            gradient[1] = p[0] * e * (t - side);
            gradient[2] = 1.0;
        }
        return p[0] * e + p[2];
    }
};

void fit_exponential(Job& job)
{
    Prepared& d = job.all;
    if (d.t.size() < 3)
    {
        job.result.problem = std::format("{} samples are too few: this curve needs 3", d.t.size());
        return;
    }
    for (double& y : d.y)
        y -= d.mean;
    const Prepared few = some_of(d, 5000);
    TwoOf          best;
    double         rate = 1.0;
    for (int k = -8; k <= 16 && !stopped(job.stop); ++k)
        for (const double side : {-1.0, 1.0})
        {
            const double b = side * std::pow(10.0, k / 4.0);
            const TwoOf  now =
                best_scale(few.all(), true, [&](double t) { return std::exp(b * (t - side)); });
            if (now.left < best.left)
            {
                best = now;
                rate = b;
            }
        }
    auto shape  = std::make_shared<ExponentialShape>();
    shape->side = rate > 0.0 ? 1.0 : -1.0;
    Found found = search_all(*shape, d, {best.a, rate, best.c}, job.stop);
    if (!take_result(job, found, "exponential"))
        return;

    const double a = found.parameters[0];
    const double b = found.parameters[1] / d.half;
    // e^(b·X) with X counted from 0 can be beyond all numbers: from the end where
    // the curve is steep then.
    if (std::abs(b) * (std::abs(d.centre - job.origin()) + d.half) > 200.0)
        job.result.x_origin = job.data.x_offset + (b > 0.0 ? job.result.x_max : job.result.x_min);
    // The value of X where the scaled curve is a: t = side.
    const double at     = d.centre + shape->side * d.half - job.origin();
    const double factor = std::exp(-b * at);
    const std::vector<double>
        derivatives{factor, -a * factor * at / d.half, 0.0, 0.0, 1.0 / d.half, 0.0, 0.0, 0.0, 1.0};
    const auto error      = standard_errors(found.qr, job.variance(found.left, 3), derivatives, 3);
    job.result.form       = std::string("y = a") + DOT + "e^(b" + DOT + job.x_name() + ") + c";
    job.result.parameters = {{"a", a * factor, error[0]},
                             {"b", b, error[1]},
                             {"c", found.parameters[2] + d.mean, error[2]}};
    auto curve            = std::make_shared<ShapeCurve>();
    curve->shape          = shape;
    curve->parameters     = found.parameters;
    curve->centre         = d.centre;
    curve->half           = d.half;
    curve->level          = d.mean;
    job.result.curve      = std::move(curve);
    job.finish(found.left);
}

// a·e^(b·u), u the logarithm of x.
struct PowerShape final : Shape
{
    double value(const double* p, double u, double* gradient) const override
    {
        const double e = std::exp(p[1] * u);
        if (gradient)
        {
            gradient[0] = e;
            gradient[1] = p[0] * e * u;
        }
        return p[0] * e;
    }
};

struct PowerCurve final : FitResult::Curve
{
    double a      = 0.0;
    double b      = 0.0;
    double middle = 0.0;   // of the logarithms
    double offset = 0.0;

    double at(double x) const override { return a * std::exp(b * (std::log(x + offset) - middle)); }
};

void fit_power(Job& job)
{
    Prepared& d = job.all;
    if (job.result.x_origin != 0.0)
    {
        job.result.problem = job.data.dates
                                 ? "A power of a date means nothing: choose another curve"
                                 : "x is too far from 0 for a power of it";
        return;
    }
    // t is the logarithm from here on, from its middle.
    data::WindowMean mean;
    std::size_t      used = 0;
    double           low  = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < d.t.size(); ++i)
    {
        const double x = job.data.x_offset + d.centre + d.t[i] * d.half;
        // Rounding of the scaled x is far below a sample's distance from 0.
        if (!(x > 1e-12 * d.half))
            continue;
        d.t[used] = std::log(x);
        d.y[used] = d.y[i];
        mean.add(data::WindowMean::of(d.t[used]));
        low = std::min(low, x);
        ++used;
    }
    job.result.left_out += d.t.size() - used;
    job.result.points = used;
    d.t.resize(used);
    d.y.resize(used);
    if (used < 2)
    {
        job.result.problem = "A power needs samples with x above 0";
        return;
    }
    job.result.x_min    = low - job.data.x_offset;
    const double middle = mean.mean;
    for (double& u : d.t)
        u -= middle;
    data::WindowDeviation about;
    for (double y : d.y)
        about.add(data::WindowDeviation::of(y));
    d.mean   = about.mean;
    d.around = about.squares;

    const Prepared few = some_of(d, 5000);
    TwoOf          best;
    double         exponent = 1.0;
    for (int k = -40; k <= 40 && !stopped(job.stop); ++k)
    {
        const double b   = k / 4.0;
        const TwoOf  now = best_scale(few.all(), false, [&](double u) { return std::exp(b * u); });
        if (now.left < best.left)
        {
            best     = now;
            exponent = b;
        }
    }
    const PowerShape shape;
    const Found      found = search_all(shape, d, {best.a, exponent}, job.stop);
    if (!take_result(job, found, "power"))
        return;
    const double a        = found.parameters[0];
    const double b        = found.parameters[1];
    const double factor   = std::exp(-b * middle);
    const auto   error    = standard_errors(found.qr,
                                       job.variance(found.left, 2),
                                       std::vector<double>{factor, -a * factor * middle, 0.0, 1.0},
                                       2);
    job.result.form       = std::string("y = a") + DOT + job.x_name() + "^b";
    job.result.parameters = {{"a", a * factor, error[0]}, {"b", b, error[1]}};
    auto curve            = std::make_shared<PowerCurve>();
    curve->a              = a;
    curve->b              = b;
    curve->middle         = middle;
    curve->offset         = job.data.x_offset;
    job.result.curve      = std::move(curve);
    job.finish(found.left);
}

// s·sin(w·t) + k·cos(w·t) + c, t from the middle of the samples: far from it the
// frequency and the phase would be nearly the same unknown.
struct SineShape final : Shape
{
    double middle = 0.0;

    explicit SineShape(double at = 0.0) : middle(at) {}

    // The parameters of the same curve around another middle.
    [[nodiscard]] std::vector<double> moved(std::vector<double> p, double to) const
    {
        const double turn = p[2] * (to - middle);
        const double s    = p[0];
        p[0]              = s * std::cos(turn) - p[1] * std::sin(turn);
        p[1]              = s * std::sin(turn) + p[1] * std::cos(turn);
        return p;
    }

    double value(const double* p, double t, double* gradient) const override
    {
        t -= middle;
        const double s = std::sin(p[2] * t);
        const double c = std::cos(p[2] * t);
        if (gradient)
        {
            gradient[0] = s;
            gradient[1] = c;
            gradient[2] = t * (p[0] * c - p[1] * s);
            gradient[3] = 1.0;
        }
        return p[0] * s + p[1] * c + p[3];
    }
};

void transform(std::vector<std::complex<double>>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i)
    {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1)
    {
        std::vector<std::complex<double>> turn(len / 2);
        for (std::size_t k = 0; k < turn.size(); ++k)
            turn[k] = std::polar(1.0, -TWO_PI * static_cast<double>(k) / static_cast<double>(len));
        for (std::size_t i = 0; i < n; i += len)
            for (std::size_t k = 0; k < turn.size(); ++k)
            {
                const auto u       = a[i + k];
                const auto v       = a[i + k + len / 2] * turn[k];
                a[i + k]           = u + v;
                a[i + k + len / 2] = u - v;
            }
    }
}

// The best sine for samples in the order of t, around 0: the highest peaks of the
// spectrum, and slower ones than it can tell apart, each followed to its minimum.
std::vector<double> start_of_sine(const Samples& s, const std::atomic<bool>* stop)
{
    const double t0   = s.x.front();
    const double span = s.x.back() - t0;
    if (!(span > 0.0))
        return {};
    // On an even grid, 4 times as long as the samples for a finer spectrum.
    std::size_t n = 64;
    while (n < s.size() && n < 65536)
        n *= 2;
    const double                      step = span / static_cast<double>(n - 1);
    std::vector<std::complex<double>> a(4 * n);
    double                            mean = 0.0;
    std::size_t                       i    = 0;
    for (std::size_t k = 0; k < n; ++k)
    {
        const double t = std::min(t0 + static_cast<double>(k) * step, s.x.back());
        while (i + 2 < s.size() && s.x[i + 1] < t)
            ++i;
        const double wide = s.x[i + 1] - s.x[i];
        const double w    = wide > 0.0 ? (t - s.x[i]) / wide : 0.0;
        a[k]              = s.y[i] + (s.y[i + 1] - s.y[i]) * w;
        mean += a[k].real() / static_cast<double>(n);
    }
    for (std::size_t k = 0; k < n; ++k)
        a[k] -= mean;
    transform(a);
    std::vector<std::pair<double, double>> peaks;   // height, turns per t
    for (std::size_t k = 1; k + 1 < 2 * n; ++k)
        if (std::norm(a[k]) >= std::norm(a[k - 1]) && std::norm(a[k]) > std::norm(a[k + 1]))
            peaks.emplace_back(std::norm(a[k]), static_cast<double>(k) / (4.0 * n * step));
    const std::size_t most = std::min<std::size_t>(peaks.size(), 3);
    std::partial_sort(peaks.begin(),
                      peaks.begin() + static_cast<std::ptrdiff_t>(most),
                      peaks.end(),
                      std::greater<>());
    std::vector<double> turns;
    for (std::size_t k = 0; k < most; ++k)
        turns.push_back(peaks[k].second);
    for (const double slow : {0.25, 0.5, 0.75, 1.0, 1.5})
        turns.push_back(slow / span);

    std::vector<double> best;
    double              least = std::numeric_limits<double>::infinity();
    const SineShape     shape(t0 + 0.5 * span);
    for (const double f : turns)
    {
        const double w = TWO_PI * f;
        RowQr        qr(3);
        for (std::size_t k = 0; k < s.size(); ++k)
        {
            const double                t = w * (s.x[k] - shape.middle);
            const std::array<double, 3> row{std::sin(t), std::cos(t), 1.0};
            qr.add(row.data(), s.y[k]);
        }
        qr.reduce();
        if (stopped(stop))
            return {};
        if (qr.independence() < 1e-9)
            continue;
        const auto x     = qr.solve();
        Found      found = search(shape, s, {x[0], x[1], w, x[2]}, stop, 30);
        if (found.left < least)
        {
            least = found.left;
            best  = std::move(found.parameters);
        }
    }
    return best.empty() ? best : shape.moved(std::move(best), 0.0);
}

void fit_sine(Job& job)
{
    Prepared& d = job.all;
    if (d.t.size() < 4)
    {
        job.result.problem = std::format("{} samples are too few: this curve needs 4", d.t.size());
        return;
    }
    for (double& y : d.y)
        y -= d.mean;
    // The spectrum needs them in the order of x.
    if (!std::is_sorted(d.t.begin(), d.t.end()))
    {
        std::vector<std::pair<double, double>> both(d.t.size());
        for (std::size_t i = 0; i < both.size(); ++i)
            both[i] = {d.t[i], d.y[i]};
        std::sort(both.begin(), both.end());
        for (std::size_t i = 0; i < both.size(); ++i)
            std::tie(d.t[i], d.y[i]) = both[i];
    }

    const SineShape                  shape;
    constexpr std::size_t            BLOCK = 65536;
    std::vector<std::vector<double>> starts;
    const std::size_t                n = d.t.size();
    if (n <= 2 * BLOCK)
        starts.push_back(start_of_sine(d.all(), job.stop));
    else
    {
        // A slow one: from the means of groups of samples.
        Prepared          means;
        const std::size_t group = (n + BLOCK - 1) / BLOCK;
        for (std::size_t i = 0; i < n; i += group)
        {
            data::WindowMean t;
            data::WindowMean y;
            for (std::size_t k = i; k < std::min(n, i + group); ++k)
            {
                t.add(data::WindowMean::of(d.t[k]));
                y.add(data::WindowMean::of(d.y[k]));
            }
            means.t.push_back(t.mean);
            means.y.push_back(y.mean);
        }
        starts.push_back(start_of_sine(means.all(), job.stop));
        // A fast one: from the first samples, then from twice as many each time, so
        // that the phase is known well enough at the end of them.
        std::size_t         used = BLOCK;
        std::vector<double> fast =
            start_of_sine({std::span(d.t).first(used), std::span(d.y).first(used)}, job.stop);
        while (!fast.empty() && 2 * used < n && !stopped(job.stop))
        {
            used *= 2;
            const Samples   part{std::span(d.t).first(used), std::span(d.y).first(used)};
            const SineShape around(0.5 * (part.x.front() + part.x.back()));
            fast = shape.moved(std::move(fast), around.middle);
            fast = search(around, part, std::move(fast), job.stop, 20).parameters;
            fast = around.moved(std::move(fast), 0.0);
        }
        starts.push_back(std::move(fast));
    }
    std::erase_if(starts, [](const auto& start) { return start.empty(); });
    if (starts.size() == 2
        && squares(shape, d.all(), starts[1], job.stop)
               < squares(shape, d.all(), starts[0], job.stop))
        starts.front().swap(starts.back());
    Found found;
    if (!starts.empty())
        found = search(shape, d.all(), std::move(starts.front()), job.stop);
    if (!take_result(job, found, "sine"))
        return;

    // Written with an amplitude above 0, a frequency above 0 and a phase.
    double       s      = found.parameters[0];
    const double k      = found.parameters[1];
    double       w      = found.parameters[2];
    double       turned = 1.0;
    if (w < 0.0)
    {
        w      = -w;
        s      = -s;
        turned = -1.0;
    }
    const double amplitude = std::hypot(s, k);
    // t = 0 is this far from the origin of the equation.
    const double away  = d.centre - job.origin();
    const double phase = std::remainder(std::atan2(k, s) - w * away / d.half, TWO_PI);
    const double a2    = amplitude * amplitude;
    // By s, k, w (as found) and c.
    const std::vector<double> derivatives{turned * s / amplitude,
                                          k / amplitude,
                                          0.0,
                                          0.0,
                                          0.0,
                                          0.0,
                                          turned / (TWO_PI * d.half),
                                          0.0,
                                          -turned * k / a2,
                                          s / a2,
                                          -turned * away / d.half,
                                          0.0,
                                          0.0,
                                          0.0,
                                          0.0,
                                          1.0};
    const auto   error     = standard_errors(found.qr, job.variance(found.left, 4), derivatives, 4);
    const double frequency = w / (TWO_PI * d.half);
    job.result.form =
        std::string("y = a") + DOT + "sin(2\xCF\x80" + DOT + "f" + DOT + job.x_name() + " + p) + c";
    job.result.parameters = {{"a", amplitude, error[0]},
                             {"f", frequency, error[1]},
                             {"p", phase, error[2]},
                             {"c", found.parameters[3] + d.mean, error[3]}};
    job.result.per_period = frequency > 0.0 ? 1.0 / frequency : 0.0;
    auto curve            = std::make_shared<ShapeCurve>();
    curve->shape          = std::make_shared<SineShape>();
    curve->parameters     = found.parameters;
    curve->centre         = d.centre;
    curve->half           = d.half;
    curve->level          = d.mean;
    job.result.curve      = std::move(curve);
    job.finish(found.left);
}

// ─── Own formula ─────────────────────────────────────────────────────────────

bool is_x(const std::string& name)
{
    return name == "x" || name == "t";
}

struct FormulaShape final : Shape
{
    ExpressionEngine         engine;
    std::vector<std::size_t> of_variable;   // the parameter of each variable; npos: x
    std::size_t              parameters = 0;
    double                   centre     = 0.0;   // the x of the formula is centre + t·half
    double                   half       = 1.0;

    double at(const double* p, double x) const
    {
        std::array<double, 2 * MOST_PARAMETERS> values{};
        for (std::size_t i = 0; i < of_variable.size(); ++i)
            values[i] = of_variable[i] == std::string::npos ? x : p[of_variable[i]];
        return engine.evaluate_values(std::span(values).first(of_variable.size()), 0.0);
    }

    double value(const double* p, double t, double* gradient) const override
    {
        const double x = centre + t * half;
        if (gradient)
        {
            std::array<double, MOST_PARAMETERS> q{};
            std::copy_n(p, parameters, q.begin());
            for (std::size_t j = 0; j < parameters; ++j)
            {
                // Its rounding and that of the difference are about as large.
                const double step  = 6e-6 * std::max(std::abs(p[j]), 1e-3);
                q[j]               = p[j] + step;
                const double above = at(q.data(), x);
                const double high  = q[j];
                q[j]               = p[j] - step;
                gradient[j]        = (above - at(q.data(), x)) / (high - q[j]);
                q[j]               = p[j];
            }
        }
        return at(p, x);
    }
};

std::vector<std::string> parameters_of(ExpressionEngine&  engine,
                                       const std::string& formula,
                                       std::string&       error)
{
    error.clear();
    if (formula.find_first_not_of(" \t") == std::string::npos)
    {
        error = "Type a formula of x with names for what is looked for, such as a * exp(-x / tau)";
        return {};
    }
    CompileOptions options;
    options.plain_names       = true;
    const CompileResult built = engine.compile(formula, options);
    if (!built.ok)
    {
        error = built.error;
        return {};
    }
    if (engine.is_stateful())
    {
        error = "Functions that look back, such as mean and deriv, cannot be fitted";
        return {};
    }
    std::vector<std::string> names;
    bool                     reads_x = false;
    for (const std::string& name : engine.variables())
    {
        if (name == "y")
        {
            error = "y is the samples: write what it should be, such as a * x + b";
            return {};
        }
        if (is_x(name))
            reads_x = true;
        else
            names.push_back(name);
    }
    if (!reads_x)
        error = "The formula does not use x";
    else if (names.empty())
        error = "The formula has nothing to look for: use names such as a and b";
    else if (names.size() > MOST_PARAMETERS)
        error = std::format("At most {} names to look for", MOST_PARAMETERS);
    if (!error.empty())
        names.clear();
    return names;
}

void fit_formula(Job& job)
{
    auto       shape = std::make_shared<FormulaShape>();
    const auto names = parameters_of(shape->engine, job.settings.formula, job.result.problem);
    if (names.empty())
        return;
    const Prepared& d = job.all;
    if (d.t.size() < names.size())
    {
        job.result.problem =
            std::format("{} samples are too few for {} parameters", d.t.size(), names.size());
        return;
    }
    shape->parameters = names.size();
    shape->centre     = d.centre - job.origin();
    shape->half       = d.half;
    for (const std::string& name : shape->engine.variables())
    {
        if (is_x(name))
            job.result.x_name = name;
        shape->of_variable.push_back(
            is_x(name) ? std::string::npos
                       : static_cast<std::size_t>(std::find(names.begin(), names.end(), name)
                                                  - names.begin()));
    }
    std::vector<double> start(names.size(), 1.0);
    std::copy_n(job.settings.start.begin(),
                std::min(start.size(), job.settings.start.size()),
                start.begin());

    // From there, and when that leads nowhere from smaller and larger ones.
    const Prepared few = some_of(d, 5000);
    Found          best;
    for (const double times : {1.0, 0.1, 10.0, 0.01, 100.0, -1.0})
    {
        std::vector<double> from = start;
        for (double& v : from)
            v *= times;
        Found now = search(*shape, few.all(), std::move(from), job.stop, 200);
        if (stopped(job.stop))
            return;
        now.converged = now.converged && now.qr.independence() > 1e-9;
        if (now.converged || !std::isfinite(best.left) || (!best.converged && now.left < best.left))
            best = std::move(now);
        if (best.converged)
            break;
    }
    if (!std::isfinite(best.left))
    {
        job.result.problem = "The formula has no value at some x with these start values";
        return;
    }
    const Found found = d.t.size() == few.t.size()
                            ? std::move(best)
                            : search(*shape, d.all(), best.parameters, job.stop);
    if (stopped(job.stop))
        return;
    if (!found.converged || found.qr.independence() < 1e-9)
    {
        job.result.problem = "The search did not end at one curve. Try other start values";
        return;
    }
    const auto error = standard_errors(found.qr,
                                       job.variance(found.left, names.size()),
                                       identity(names.size()),
                                       names.size());
    for (std::size_t j = 0; j < names.size(); ++j)
        job.result.parameters.push_back({names[j], found.parameters[j], error[j]});
    job.result.form   = "y = " + job.settings.formula;
    auto curve        = std::make_shared<ShapeCurve>();
    curve->shape      = shape;
    curve->parameters = found.parameters;
    curve->centre     = d.centre;
    curve->half       = d.half;
    job.result.curve  = std::move(curve);
    job.finish(found.left);
}

}   // namespace

FitResult fit_curve(const FitData& data, const FitSettings& settings, const std::atomic<bool>* stop)
{
    Job               job{data, settings, stop, {}, {}};
    Prepared&         d = job.all;
    FitResult&        r = job.result;
    const std::size_t n = std::min(data.x.size(), data.y.size());

    double low  = std::numeric_limits<double>::infinity();
    double high = -low;
    d.t.reserve(n);
    d.y.reserve(n);
    data::WindowDeviation about;
    for (std::size_t i = 0; i < n; ++i)
    {
        if (!std::isfinite(data.x[i]) || !std::isfinite(data.y[i]))
            continue;
        d.t.push_back(data.x[i]);
        d.y.push_back(data.y[i]);
        about.add(data::WindowDeviation::of(data.y[i]));
        low  = std::min(low, data.x[i]);
        high = std::max(high, data.x[i]);
    }
    r.points   = d.t.size();
    r.left_out = n - r.points;
    if (r.points == 0)
    {
        r.problem = "There are no samples here";
        return r;
    }
    r.x_min  = low;
    r.x_max  = high;
    d.centre = low + (high - low) * 0.5;
    d.half   = high > low ? (high - low) * 0.5 : 1.0;
    for (double& t : d.t)
        t = (t - d.centre) / d.half;
    d.mean   = about.mean;
    d.around = about.squares;
    // A few units in the last place of each y, also when a level is taken from them.
    const double digits = 4.0 * std::numeric_limits<double>::epsilon();
    d.rounding = digits * digits * (d.around + static_cast<double>(r.points) * d.mean * d.mean);
    // What a fit says about x = 0 is of no use when that is far away.
    const double farthest = std::max(std::abs(data.x_offset + low), std::abs(data.x_offset + high));
    if (data.dates || farthest > 1000.0 * (high - low))
        r.x_origin = std::floor(data.x_offset + low);

    switch (settings.model)
    {
        case FitModel::Line:
            fit_polynomial(job, 1);
            break;
        case FitModel::Polynomial:
            fit_polynomial(job, std::clamp(settings.degree, 2, 5));
            break;
        case FitModel::Exponential:
            fit_exponential(job);
            break;
        case FitModel::Power:
            fit_power(job);
            break;
        case FitModel::Sine:
            fit_sine(job);
            break;
        case FitModel::Formula:
            fit_formula(job);
            break;
    }
    if (stopped(stop))
        r.problem = "Stopped";
    if (settings.model != FitModel::Formula)
        r.x_name = job.x_name();
    for (FitParameter& p : r.parameters)
        if (p.value == 0.0)
            p.value = 0.0;   // -0 reads as "- 0"
    const auto finite = [](const FitParameter& p) { return std::isfinite(p.value); };
    if (r.ok() && !std::all_of(r.parameters.begin(), r.parameters.end(), finite))
        r.problem = "The numbers of this curve are too large";
    if (!r.problem.empty())
        r.curve = nullptr;
    return r;
}

std::vector<std::string> fit_formula_parameters(const std::string& formula, std::string& error)
{
    ExpressionEngine engine;
    return parameters_of(engine, formula, error);
}

std::string fit_equation(const FitResult& result, const FitSettings& settings, int digits)
{
    if (result.parameters.empty())
        return {};
    const std::string& x   = result.x_name;
    const auto&        p   = result.parameters;
    const auto         num = [&](std::size_t i) { return number(p[i].value, digits); };
    std::string        out = "y = ";
    switch (settings.model)
    {
        case FitModel::Line:
        case FitModel::Polynomial:
            for (std::size_t i = 0; i < p.size(); ++i)
            {
                const int power = static_cast<int>(p.size() - 1 - i);
                out += i == 0 ? num(0) : added(p[i].value, digits);
                if (power > 0)
                    out += DOT + x + power_text(power);
            }
            return out;
        case FitModel::Exponential:
            return out + num(0) + DOT + "e^(" + num(1) + DOT + x + ")" + added(p[2].value, digits);
        case FitModel::Power:
            return out + num(0) + DOT + x + "^" + (p[1].value < 0.0 ? "(" + num(1) + ")" : num(1));
        case FitModel::Sine:
            return out + num(0) + DOT + "sin(2\xCF\x80" + DOT + num(1) + DOT + x
                   + added(p[2].value, digits) + ")" + added(p[3].value, digits);
        case FitModel::Formula:
            out += settings.formula;
            for (std::size_t i = 0; i < p.size(); ++i)
                out += ", " + p[i].name + " = " + num(i);
            return out;
    }
    return {};
}

}   // namespace spectra
