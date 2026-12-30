#include <ranges>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

#include "axis_scale.hpp"
#include "data_origin.hpp"

namespace spectra
{

BandSeries::BandSeries(std::span<const float> x,
                       std::span<const float> lower,
                       std::span<const float> upper)
{
    set_data(x, lower, upper);
}

BandSeries& BandSeries::set_data(std::span<const float> x,
                                 std::span<const float> lower,
                                 std::span<const float> upper)
{
    if (x.size() != lower.size() || x.size() != upper.size())
        throw std::invalid_argument("BandSeries requires equally sized x, lower, and upper arrays");

    x_.assign(x.begin(), x.end());
    lower_.assign(lower.begin(), lower.end());
    upper_.assign(upper.begin(), upper.end());
    rebuild_geometry();
    dirty_ = true;
    return *this;
}

void BandSeries::set_data_f64(std::span<const double> x,
                              std::span<const double> lower,
                              std::span<const double> upper)
{
    std::vector<double> bounds(lower.begin(), lower.end());
    bounds.insert(bounds.end(), upper.begin(), upper.end());
    const double x_origin = detail::choose_data_origin(x);
    const double y_origin = detail::choose_data_origin(bounds);
    set_data(std::span<const float>(detail::to_float_offsets(x, x_origin)),
             std::span<const float>(detail::to_float_offsets(lower, y_origin)),
             std::span<const float>(detail::to_float_offsets(upper, y_origin)));
    x_offset_ = x_origin;
    y_offset_ = y_origin;
}

void BandSeries::rebuild_geometry()
{
    line_x_.clear();
    line_y_.clear();
    fill_verts_.clear();

    if (x_.empty())
        return;

    line_x_.reserve(x_.size() * 2 + 1);
    line_y_.reserve(x_.size() * 2 + 1);
    for (size_t i = 0; i < x_.size(); ++i)
    {
        line_x_.push_back(x_[i]);
        line_y_.push_back(upper_[i]);
    }
    line_x_.push_back(std::numeric_limits<float>::quiet_NaN());
    line_y_.push_back(std::numeric_limits<float>::quiet_NaN());
    for (size_t i = 0; i < x_.size(); ++i)
    {
        line_x_.push_back(x_[i]);
        line_y_.push_back(lower_[i]);
    }

    if (x_.size() < 2)
        return;

    fill_verts_.reserve((x_.size() - 1) * 18);
    auto push_vertex = [this](float x_value, float y_value)
    {
        fill_verts_.push_back(x_value);
        fill_verts_.push_back(y_value);
        fill_verts_.push_back(1.0f);
    };

    for (size_t i = 0; i + 1 < x_.size(); ++i)
    {
        if (!std::isfinite(x_[i]) || !std::isfinite(x_[i + 1]) || !std::isfinite(lower_[i])
            || !std::isfinite(lower_[i + 1]) || !std::isfinite(upper_[i])
            || !std::isfinite(upper_[i + 1]))
        {
            continue;
        }

        push_vertex(x_[i], lower_[i]);
        push_vertex(x_[i], upper_[i]);
        push_vertex(x_[i + 1], upper_[i + 1]);
        push_vertex(x_[i], lower_[i]);
        push_vertex(x_[i + 1], upper_[i + 1]);
        push_vertex(x_[i + 1], lower_[i + 1]);
    }
}

// ─── Helper: percentile via linear interpolation ────────────────────────────

static float percentile(const std::vector<float>& sorted, float p)
{
    if (sorted.empty())
        return 0.0f;
    if (sorted.size() == 1)
        return sorted[0];

    float idx = p * static_cast<float>(sorted.size() - 1);
    auto  lo  = static_cast<size_t>(std::floor(idx));
    auto  hi  = static_cast<size_t>(std::ceil(idx));
    if (lo == hi)
        return sorted[lo];
    float frac = idx - static_cast<float>(lo);
    return sorted[lo] * (1.0f - frac) + sorted[hi] * frac;
}

// ─── Helper: Gaussian KDE ───────────────────────────────────────────────────

static float gaussian_kde(float x, const std::vector<float>& data, float bandwidth)
{
    float sum = 0.0f;
    auto  n   = static_cast<float>(data.size());
    for (float d : data)
    {
        float z = (x - d) / bandwidth;
        sum += std::exp(-0.5f * z * z);
    }
    constexpr float INV_SQRT_2PI = 0.3989422804014327f;
    return sum * INV_SQRT_2PI / (n * bandwidth);
}

// ─── NaN constant for line breaks ───────────────────────────────────────────

static constexpr float NAN_BREAK = std::numeric_limits<float>::quiet_NaN();

// ─── Helper: emit vertex {x, y, alpha} into interleaved buffer ─────────────
static void emit_vert(std::vector<float>& buf, float x, float y, float alpha)
{
    buf.push_back(x);
    buf.push_back(y);
    buf.push_back(alpha);
}

// ─── Helper: compute gradient alpha for a horizontal position ──────────────
// Returns alpha in [lo_alpha, hi_alpha] based on where x falls in [x_min, x_max].
// Left edge is brighter (hi_alpha), right edge is darker (lo_alpha).
static float grad_alpha(float x,
                        float x_min,
                        float x_max,
                        bool  gradient,
                        float hi_alpha = 1.0f,
                        float lo_alpha = 0.45f)
{
    if (!gradient)
        return 1.0f;
    if (x_max <= x_min)
        return hi_alpha;
    float t = (x - x_min) / (x_max - x_min);   // 0 = left, 1 = right
    return hi_alpha + t * (lo_alpha - hi_alpha);
}

// ─── Helper: emit a filled quad as 2 triangles (6 vertices) with gradient ──
static void emit_filled_quad(std::vector<float>& buf,
                             float               x0,
                             float               y0,
                             float               x1,
                             float               y1,
                             bool                gradient)
{
    float a0 = 1.0f;                      // left alpha (always bright)
    float a1 = gradient ? 0.45f : 1.0f;   // right alpha (dim)
    // Triangle 1: bottom-left, bottom-right, top-left
    emit_vert(buf, x0, y0, a0);
    emit_vert(buf, x1, y0, a1);
    emit_vert(buf, x0, y1, a0);
    // Triangle 2: top-left, bottom-right, top-right
    emit_vert(buf, x0, y1, a0);
    emit_vert(buf, x1, y0, a1);
    emit_vert(buf, x1, y1, a1);
}

// ─── Helper: emit a filled quad whose gradient runs along y ────────────────
// Horizontal bars use this so the gradient spans the bar thickness (top edge
// bright, bottom edge dim), matching vertical bars, whose gradient spans their
// width.  The shading is then independent of bar length and sign.
static void emit_filled_quad_ygrad(std::vector<float>& buf,
                                   float               x0,
                                   float               y0,
                                   float               x1,
                                   float               y1,
                                   bool                gradient)
{
    float a_bot = gradient ? 0.45f : 1.0f;   // y0 edge (dim)
    float a_top = 1.0f;                      // y1 edge (always bright)
    emit_vert(buf, x0, y0, a_bot);
    emit_vert(buf, x1, y0, a_bot);
    emit_vert(buf, x0, y1, a_top);
    emit_vert(buf, x0, y1, a_top);
    emit_vert(buf, x1, y0, a_bot);
    emit_vert(buf, x1, y1, a_top);
}

// ─── Helper: emit a filled triangle with per-vertex alpha ──────────────────
static void emit_filled_tri(std::vector<float>& buf,
                            float               x0,
                            float               y0,
                            float               a0,
                            float               x1,
                            float               y1,
                            float               a1,
                            float               x2,
                            float               y2,
                            float               a2)
{
    emit_vert(buf, x0, y0, a0);
    emit_vert(buf, x1, y1, a1);
    emit_vert(buf, x2, y2, a2);
}

// ═══════════════════════════════════════════════════════════════════════════
// BoxPlotSeries
// ═══════════════════════════════════════════════════════════════════════════

BoxPlotStats BoxPlotSeries::compute_stats(std::span<const float> values)
{
    BoxPlotStats result;
    if (values.empty())
        return result;

    std::vector<float> sorted(values.begin(), values.end());
    // Remove non-finite samples (NaN and +/-inf) so quartiles, fences and whiskers stay finite.
    sorted.erase(
        std::remove_if(sorted.begin(), sorted.end(), [](float v) { return !std::isfinite(v); }),
        sorted.end());
    if (sorted.empty())
        return result;

    std::sort(sorted.begin(), sorted.end());

    result.count  = sorted.size();
    result.median = percentile(sorted, 0.5f);
    result.q1     = percentile(sorted, 0.25f);
    result.q3     = percentile(sorted, 0.75f);

    float iqr        = result.q3 - result.q1;
    float low_fence  = result.q1 - 1.5f * iqr;
    float high_fence = result.q3 + 1.5f * iqr;

    // Whiskers extend to the most extreme data point within the fences
    result.whisker_low  = sorted.front();
    result.whisker_high = sorted.back();
    for (float v : sorted)
    {
        if (v >= low_fence)
        {
            result.whisker_low = v;
            break;
        }
    }
    for (float& it : std::ranges::reverse_view(sorted))
    {
        if (it <= high_fence)
        {
            result.whisker_high = it;
            break;
        }
    }

    // Outliers
    for (float v : sorted)
    {
        if (v < low_fence || v > high_fence)
        {
            result.outliers.push_back(v);
        }
    }

    return result;
}

// The stored form of the position `x` of a new box or violin.  The first one that
// float rounds visibly becomes the series' x_offset; move(x) then moves the stored ones.
template <typename Move>
static float stored_position(double x, double& x_offset, bool& own_origin, const Move& move)
{
    constexpr double VISIBLE_ERROR = 1e-3;
    if (x_offset == 0.0 && std::isfinite(x)
        && std::abs(static_cast<double>(static_cast<float>(x)) - x) > VISIBLE_ERROR)
    {
        x_offset   = x;
        own_origin = true;
        move(x);
    }
    return static_cast<float>(own_origin ? x - x_offset : x);
}

BoxPlotSeries& BoxPlotSeries::add_box(double x_position, std::span<const float> values)
{
    return add_box(x_position, compute_stats(values));
}

BoxPlotSeries& BoxPlotSeries::add_box(double                 x_position,
                                      float                  median,
                                      float                  q1,
                                      float                  q3,
                                      float                  whisker_low,
                                      float                  whisker_high,
                                      std::span<const float> outliers)
{
    BoxPlotStats s;
    s.median       = median;
    s.q1           = q1;
    s.q3           = q3;
    s.whisker_low  = whisker_low;
    s.whisker_high = whisker_high;
    s.outliers.assign(outliers.begin(), outliers.end());
    return add_box(x_position, std::move(s));
}

BoxPlotSeries& BoxPlotSeries::add_box(double x_position, BoxPlotStats stats)
{
    positions_.push_back(stored_position(x_position,
                                         x_offset_,
                                         own_origin_,
                                         [this](double origin)
                                         {
                                             for (float& p : positions_)
                                                 p = static_cast<float>(p - origin);
                                         }));
    stats_.push_back(std::move(stats));
    dirty_ = true;
    rebuild_geometry();
    return *this;
}

void BoxPlotSeries::rebuild_geometry()
{
    line_x_.clear();
    line_y_.clear();
    fill_verts_.clear();
    outlier_x_.clear();
    outlier_y_.clear();

    float hw = box_width_ * 0.5f;

    // Median segments (x0, x1, y), appended after every box outline and whisker.
    std::vector<std::array<float, 3>> medians;
    medians.reserve(positions_.size());

    for (size_t i = 0; i < positions_.size(); ++i)
    {
        float               x = positions_[i];
        const BoxPlotStats& s = stats_[i];

        // Notch extent: median +/- 1.57 * IQR / sqrt(n) (McGill et al. 1978), clamped to the box.
        float notch_lo  = s.median;
        float notch_hi  = s.median;
        bool  has_notch = false;
        float median_hw = hw;
        if (notched_ && s.count > 0)
        {
            float half = 1.57f * (s.q3 - s.q1) / std::sqrt(static_cast<float>(s.count));
            notch_lo   = std::max(s.q1, s.median - half);
            notch_hi   = std::min(s.q3, s.median + half);
            has_notch  = std::isfinite(notch_lo) && std::isfinite(notch_hi) && notch_hi > notch_lo;
            if (has_notch)
                median_hw = hw * 0.5f;   // box waist at the median
        }

        if (has_notch)
        {
            // ── Fill: notched box as four horizontal bands (Q1..lo, lo..med, med..hi, hi..Q3) ──
            const float a_left   = 1.0f;
            const float a_right  = gradient_ ? 0.45f : 1.0f;
            auto        alpha_at = [&](float px)
            {
                float t = hw > 0.0f ? (px - (x - hw)) / (2.0f * hw) : 0.0f;
                return a_left + (a_right - a_left) * t;
            };
            auto band = [&](float y0, float hw0, float y1, float hw1)
            {
                float bl = x - hw0, br = x + hw0, tl = x - hw1, tr = x + hw1;
                emit_filled_tri(fill_verts_,
                                bl,
                                y0,
                                alpha_at(bl),
                                br,
                                y0,
                                alpha_at(br),
                                tl,
                                y1,
                                alpha_at(tl));
                emit_filled_tri(fill_verts_,
                                tl,
                                y1,
                                alpha_at(tl),
                                br,
                                y0,
                                alpha_at(br),
                                tr,
                                y1,
                                alpha_at(tr));
            };
            band(s.q1, hw, notch_lo, hw);
            band(notch_lo, hw, s.median, median_hw);
            band(s.median, median_hw, notch_hi, hw);
            band(notch_hi, hw, s.q3, hw);

            // ── Outline: notched box polygon ──
            const float ox[] = {x - hw,
                                x - hw,
                                x - median_hw,
                                x - hw,
                                x - hw,
                                x + hw,
                                x + hw,
                                x + median_hw,
                                x + hw,
                                x + hw,
                                x - hw};
            const float oy[] = {s.q1,
                                notch_lo,
                                s.median,
                                notch_hi,
                                s.q3,
                                s.q3,
                                notch_hi,
                                s.median,
                                notch_lo,
                                s.q1,
                                s.q1};
            for (size_t k = 0; k < std::size(ox); ++k)
            {
                line_x_.push_back(ox[k]);
                line_y_.push_back(oy[k]);
            }
            line_x_.push_back(NAN_BREAK);
            line_y_.push_back(NAN_BREAK);
        }
        else
        {
            // ── Fill: box rectangle (Q1 to Q3) ──
            emit_filled_quad(fill_verts_, x - hw, s.q1, x + hw, s.q3, gradient_);

            // ── Outline: box rectangle ──
            line_x_.push_back(x - hw);
            line_y_.push_back(s.q1);
            line_x_.push_back(x - hw);
            line_y_.push_back(s.q3);
            line_x_.push_back(x + hw);
            line_y_.push_back(s.q3);
            line_x_.push_back(x + hw);
            line_y_.push_back(s.q1);
            line_x_.push_back(x - hw);
            line_y_.push_back(s.q1);
            line_x_.push_back(NAN_BREAK);
            line_y_.push_back(NAN_BREAK);
        }

        // Median line (spans the waist of a notched box), emitted after the loop
        medians.push_back({x - median_hw, x + median_hw, s.median});

        // ── Whiskers ──
        float cap_hw = hw * 0.5f;

        // Lower whisker
        line_x_.push_back(x);
        line_y_.push_back(s.q1);
        line_x_.push_back(x);
        line_y_.push_back(s.whisker_low);
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);

        // Lower cap
        line_x_.push_back(x - cap_hw);
        line_y_.push_back(s.whisker_low);
        line_x_.push_back(x + cap_hw);
        line_y_.push_back(s.whisker_low);
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);

        // Upper whisker
        line_x_.push_back(x);
        line_y_.push_back(s.q3);
        line_x_.push_back(x);
        line_y_.push_back(s.whisker_high);
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);

        // Upper cap
        line_x_.push_back(x - cap_hw);
        line_y_.push_back(s.whisker_high);
        line_x_.push_back(x + cap_hw);
        line_y_.push_back(s.whisker_high);
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);

        // ── Outliers ──
        if (show_outliers_)
        {
            for (float o : s.outliers)
            {
                outlier_x_.push_back(x);
                outlier_y_.push_back(o);
            }
        }
    }

    // ── Median lines last, so they can be drawn on top in their own colour ──
    median_first_point_ = line_x_.size();
    for (const auto& [x0, x1, y] : medians)
    {
        line_x_.push_back(x0);
        line_y_.push_back(y);
        line_x_.push_back(x1);
        line_y_.push_back(y);
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ViolinSeries
// ═══════════════════════════════════════════════════════════════════════════

ViolinSeries& ViolinSeries::add_violin(double x_position, std::span<const float> values)
{
    ViolinData vd;
    vd.x_position = stored_position(x_position,
                                    x_offset_,
                                    own_origin_,
                                    [this](double origin)
                                    {
                                        for (ViolinData& v : violins_)
                                            v.x_position =
                                                static_cast<float>(v.x_position - origin);
                                    });
    vd.values.assign(values.begin(), values.end());
    // Remove non-finite samples (NaN and +/-inf); a single inf would poison the KDE.
    vd.values.erase(std::remove_if(vd.values.begin(),
                                   vd.values.end(),
                                   [](float v) { return !std::isfinite(v); }),
                    vd.values.end());
    violins_.push_back(std::move(vd));
    dirty_ = true;
    rebuild_geometry();
    return *this;
}

void ViolinSeries::compute_density(const ViolinData& violin, int resolution, Density& out)
{
    out.resolution = resolution;

    std::vector<float>& sorted = out.sorted;
    sorted                     = violin.values;
    std::sort(sorted.begin(), sorted.end());

    // Range math in double: data_max - data_min can exceed FLT_MAX for finite inputs.
    double data_min = sorted.front();
    double range    = static_cast<double>(sorted.back()) - data_min;
    // Constant data: center a window on the value, scaled to its magnitude so that
    // y samples stay distinct even for large |v| (float spacing grows with magnitude).
    double const_pad = 0.0;
    if (range == 0.0)
    {
        const_pad = std::max(1.0, std::abs(data_min) * 1e-3);
        data_min -= const_pad;
        range = 2.0 * const_pad;
    }

    // Silverman's rule of thumb for bandwidth
    auto   n_d     = static_cast<double>(sorted.size());
    double mean    = 0.0;
    double std_dev = 0.0;
    for (float v : sorted)
        mean += v;
    mean /= n_d;
    for (float v : sorted)
        std_dev += (v - mean) * (v - mean);
    std_dev = std::sqrt(std_dev / n_d);
    if (!(std_dev > 0.0) || !std::isfinite(std_dev))
        std_dev = const_pad > 0.0 ? const_pad : std::max(1.0, range * 0.25);
    auto bandwidth = static_cast<float>(1.06 * std_dev * std::pow(n_d, -0.2));

    // Evaluate KDE at resolution points
    out.y.resize(static_cast<size_t>(resolution));
    out.width.resize(static_cast<size_t>(resolution));
    float max_kde = 0.0f;

    for (int i = 0; i < resolution; ++i)
    {
        double t     = static_cast<double>(i) / static_cast<double>(resolution - 1);
        auto   y     = static_cast<float>(data_min + t * range);
        out.y[i]     = y;
        out.width[i] = gaussian_kde(y, sorted, bandwidth);
        max_kde      = std::max(max_kde, out.width[i]);
    }

    // Normalize KDE to fit within violin_width
    if (max_kde > 0.0f)
    {
        for (int i = 0; i < resolution; ++i)
            out.width[i] /= max_kde;
    }
}

void ViolinSeries::rebuild_geometry()
{
    line_x_.clear();
    line_y_.clear();
    fill_verts_.clear();

    float hw = violin_width_ * 0.5f;

    densities_.resize(violins_.size());
    for (size_t v = 0; v < violins_.size(); ++v)
    {
        const ViolinData& vd = violins_[v];
        if (vd.values.empty())
            continue;

        Density& density = densities_[v];
        if (density.resolution != resolution_)
            compute_density(vd, resolution_, density);
        const std::vector<float>& sorted   = density.sorted;
        const std::vector<float>& y_vals   = density.y;
        const std::vector<float>& kde_vals = density.width;

        // ── Fill: triangulated violin shape (horizontal slices) ──
        for (int i = 0; i < resolution_ - 1; ++i)
        {
            float rx0 = vd.x_position + kde_vals[i] * hw;
            float lx0 = vd.x_position - kde_vals[i] * hw;
            float rx1 = vd.x_position + kde_vals[i + 1] * hw;
            float lx1 = vd.x_position - kde_vals[i + 1] * hw;
            float y0  = y_vals[i];
            float y1  = y_vals[i + 1];

            // Gradient: center is bright (1.0), both outer edges are equally dim.
            // Alpha depends on distance from the center so the mirrored halves match.
            float ac  = 1.0f;   // center alpha (always bright)
            float ar0 = grad_alpha(rx0, vd.x_position, rx0, gradient_);
            float ar1 = grad_alpha(rx1, vd.x_position, rx1, gradient_);
            float al0 = ar0;
            float al1 = ar1;

            // Right half quad
            emit_filled_tri(fill_verts_, vd.x_position, y0, ac, rx0, y0, ar0, rx1, y1, ar1);
            emit_filled_tri(fill_verts_,
                            vd.x_position,
                            y0,
                            ac,
                            rx1,
                            y1,
                            ar1,
                            vd.x_position,
                            y1,
                            ac);
            // Left half quad
            emit_filled_tri(fill_verts_, vd.x_position, y0, ac, lx0, y0, al0, lx1, y1, al1);
            emit_filled_tri(fill_verts_,
                            vd.x_position,
                            y0,
                            ac,
                            lx1,
                            y1,
                            al1,
                            vd.x_position,
                            y1,
                            ac);
        }

        // ── Outline: violin contour ──
        // Right half (going up)
        for (int i = 0; i < resolution_; ++i)
        {
            line_x_.push_back(vd.x_position + kde_vals[i] * hw);
            line_y_.push_back(y_vals[i]);
        }
        // Left half (going down)
        for (int i = resolution_ - 1; i >= 0; --i)
        {
            line_x_.push_back(vd.x_position - kde_vals[i] * hw);
            line_y_.push_back(y_vals[i]);
        }
        // Close the shape
        line_x_.push_back(vd.x_position + kde_vals[0] * hw);
        line_y_.push_back(y_vals[0]);
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);

        // ── Inner box plot (thin) ──
        if (show_box_)
        {
            float q1     = percentile(sorted, 0.25f);
            float median = percentile(sorted, 0.5f);
            float q3     = percentile(sorted, 0.75f);
            float bw     = hw * 0.15f;

            // Inner box fill (darker)
            emit_filled_quad(fill_verts_,
                             vd.x_position - bw,
                             q1,
                             vd.x_position + bw,
                             q3,
                             gradient_);

            // Inner box outline
            line_x_.push_back(vd.x_position - bw);
            line_y_.push_back(q1);
            line_x_.push_back(vd.x_position - bw);
            line_y_.push_back(q3);
            line_x_.push_back(vd.x_position + bw);
            line_y_.push_back(q3);
            line_x_.push_back(vd.x_position + bw);
            line_y_.push_back(q1);
            line_x_.push_back(vd.x_position - bw);
            line_y_.push_back(q1);
            line_x_.push_back(NAN_BREAK);
            line_y_.push_back(NAN_BREAK);

            // Median line
            line_x_.push_back(vd.x_position - bw);
            line_y_.push_back(median);
            line_x_.push_back(vd.x_position + bw);
            line_y_.push_back(median);
            line_x_.push_back(NAN_BREAK);
            line_y_.push_back(NAN_BREAK);
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// HistogramSeries
// ═══════════════════════════════════════════════════════════════════════════

HistogramSeries::HistogramSeries(std::span<const float> values, int bins)
{
    set_data(values, bins);
}

HistogramSeries& HistogramSeries::set_data(std::span<const float> values, int bins)
{
    raw_values_.assign(values.begin(), values.end());
    // Non-finite samples cannot be assigned to finite-width bins.
    raw_values_.erase(std::remove_if(raw_values_.begin(),
                                     raw_values_.end(),
                                     [](float v) { return !std::isfinite(v); }),
                      raw_values_.end());
    bins_  = bins;
    dirty_ = true;
    rebuild_geometry();
    return *this;
}

void HistogramSeries::rebuild_geometry()
{
    line_x_.clear();
    line_y_.clear();
    fill_verts_.clear();
    bin_edges_.clear();
    bin_counts_.clear();

    if (raw_values_.empty() || bins_ <= 0)
        return;

    // Range and bin math in double: hi - lo can exceed FLT_MAX for finite inputs, and a
    // fixed +1 widening is lost to rounding once |lo| >= 2^24.
    double lo = *std::min_element(raw_values_.begin(), raw_values_.end());
    double hi = *std::max_element(raw_values_.begin(), raw_values_.end());
    if (bin_range_)
    {
        lo = std::min(lo, bin_range_->first);
        hi = std::max(hi, bin_range_->second);
    }
    if (lo == hi)
    {
        double pad = std::max(1.0, std::abs(lo) * 1e-6);
        if (lo + pad <= static_cast<double>(std::numeric_limits<float>::max()))
            hi = lo + pad;
        else
            lo = hi - pad;
    }

    double bin_width = (hi - lo) / static_cast<double>(bins_);

    // Compute bin edges (the last edge is pinned to hi so it never rounds past FLT_MAX)
    bin_edges_.resize(bins_ + 1);
    for (int i = 0; i < bins_; ++i)
        bin_edges_[i] = static_cast<float>(lo + static_cast<double>(i) * bin_width);
    bin_edges_[bins_] = static_cast<float>(hi);

    // Count values in each bin, as integers: a float stays at 2^24 when 1 is added.
    std::vector<uint64_t> counts(static_cast<size_t>(bins_), 0);
    for (float v : raw_values_)
    {
        double t   = (static_cast<double>(v) - lo) / bin_width;
        int    idx = bins_ - 1;
        if (std::isfinite(t) && t < static_cast<double>(bins_))
            idx = t <= 0.0 ? 0 : static_cast<int>(t);
        if (idx >= bins_)
            idx = bins_ - 1;
        ++counts[static_cast<size_t>(idx)];
    }

    // Cumulative
    if (cumulative_)
    {
        for (size_t i = 1; i < counts.size(); ++i)
            counts[i] += counts[i - 1];
    }

    // Density normalization. A cumulative density histogram is a CDF, so it is normalized
    // by the sample count only and ends at 1; a plain density is divided by bin width too.
    const auto   total   = static_cast<double>(raw_values_.size());
    const double divisor = !density_ ? 1.0 : cumulative_ ? total : total * bin_width;
    bin_counts_.reserve(counts.size());
    for (uint64_t count : counts)
        bin_counts_.push_back(static_cast<float>(static_cast<double>(count) / divisor));

    // ── Fill: one filled quad per bin ──
    for (int i = 0; i < bins_; ++i)
    {
        if (bin_counts_[i] > 0.0f)
            emit_filled_quad(fill_verts_,
                             bin_edges_[i],
                             0.0f,
                             bin_edges_[i + 1],
                             bin_counts_[i],
                             gradient_);
    }

    // ── Outline: step-function contour ──
    line_x_.push_back(bin_edges_[0]);
    line_y_.push_back(0.0f);

    for (int i = 0; i < bins_; ++i)
    {
        float edge_l = bin_edges_[i];
        float edge_r = bin_edges_[i + 1];
        line_x_.push_back(edge_l);
        line_y_.push_back(bin_counts_[i]);
        line_x_.push_back(edge_r);
        line_y_.push_back(bin_counts_[i]);
    }

    line_x_.push_back(bin_edges_[bins_]);
    line_y_.push_back(0.0f);

    // ── Edges between adjacent bins, so the bins read as flat bars side by side.
    // Drawn top-down to the baseline (the outline keeps ending at y = 0); the
    // step contour above already covers each edge above the shorter bin.
    for (int i = 1; i < bins_; ++i)
    {
        const float top = std::min(bin_counts_[i - 1], bin_counts_[i]);
        if (!(top > 0.0f))
            continue;
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);
        line_x_.push_back(bin_edges_[i]);
        line_y_.push_back(top);
        line_x_.push_back(bin_edges_[i]);
        line_y_.push_back(0.0f);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// BarSeries
// ═══════════════════════════════════════════════════════════════════════════

BarSeries::BarSeries(std::span<const float> positions, std::span<const float> heights)
{
    set_data(positions, heights);
}

BarSeries& BarSeries::set_data(std::span<const float> positions, std::span<const float> heights)
{
    positions_.assign(positions.begin(), positions.end());
    heights_.assign(heights.begin(), heights.end());
    dirty_ = true;
    rebuild_geometry();
    return *this;
}

void BarSeries::set_data_f64(std::span<const double> positions, std::span<const double> heights)
{
    position_origin_ = detail::choose_data_origin(positions);
    set_data(std::span<const float>(detail::to_float_offsets(positions, position_origin_)),
             std::span<const float>(detail::to_float_offsets(heights, 0.0)));
    (orientation_ == BarOrientation::Vertical ? x_offset_ : y_offset_) = position_origin_;
}

float BarSeries::bar_base(size_t i) const
{
    return i < layout_bases_.size() ? layout_bases_[i] : baseline_;
}

float BarSeries::bar_top(size_t i) const
{
    if (i >= heights_.size())
        return bar_base(i);
    return layout_stacked_ ? bar_base(i) + heights_[i] : heights_[i];
}

bool BarSeries::set_layout(float                offset,
                           float                width,
                           std::vector<float>   bases,
                           bool                 stacked,
                           std::optional<float> origin,
                           std::vector<uint8_t> covered)
{
    if (offset == layout_offset_ && width == layout_width_ && stacked == layout_stacked_
        && origin == layout_origin_ && bases == layout_bases_ && covered == layout_covered_)
        return false;
    layout_offset_  = offset;
    layout_width_   = width;
    layout_bases_   = std::move(bases);
    layout_stacked_ = stacked;
    layout_origin_  = origin;
    layout_covered_ = std::move(covered);
    dirty_.restyle();
    rebuild_geometry();
    return true;
}

BarSeries::Rounded BarSeries::rounded(size_t i) const
{
    if (!(corner_radius_ > 0.0f))
        return Rounded::None;
    if (layout_stacked_ && i < heights_.size() && heights_[i] == 0.0f)
        return Rounded::Hidden;
    if (i < layout_covered_.size() && layout_covered_[i] != 0)
        return Rounded::None;
    return !bottoms_.empty() && bar_base(i) != baseline_ ? Rounded::Both : Rounded::End;
}

bool BarSeries::set_pixel_scale(ScaleType xscale,
                                ScaleType yscale,
                                double    x_per_px,
                                double    y_per_px,
                                float     stroke_scale)
{
    x_per_px = std::abs(x_per_px);   // the axis may be reversed
    y_per_px = std::abs(y_per_px);
    if (!(x_per_px > 0.0) || !(y_per_px > 0.0) || !std::isfinite(x_per_px)
        || !std::isfinite(y_per_px) || !(stroke_scale > 0.0f) || !std::isfinite(stroke_scale))
        return false;
    const auto same = [](double a, double b) { return std::abs(a - b) <= 1e-4 * std::abs(b); };
    if (xscale == xscale_ && yscale == yscale_ && stroke_scale == stroke_scale_
        && same(x_per_px, x_per_px_) && same(y_per_px, y_per_px_))
        return false;
    xscale_       = xscale;
    yscale_       = yscale;
    x_per_px_     = x_per_px;
    y_per_px_     = y_per_px;
    stroke_scale_ = stroke_scale;
    return corner_radius_ > 0.0f;
}

// The fill and outline of bar @p i with round corners, or nothing for a hidden one; false,
// adding nothing, when its corners are square.
bool BarSeries::add_rounded_bar(size_t i)
{
    const Rounded ends = rounded(i);
    if (ends == Rounded::Hidden)
        return true;
    if (ends == Rounded::None || !(x_per_px_ > 0.0) || !(y_per_px_ > 0.0))
        return false;

    // Points along an axis, in pixels from its origin and back.  The arcs are round there
    // and not in data units.
    struct Axis
    {
        ScaleType scale;
        double    offset;
        double    per_px;

        [[nodiscard]] double to_px(double v) const
        {
            return (is_nonlinear_scale(scale) ? to_axis_space(scale, v + offset) : v) / per_px;
        }
        [[nodiscard]] double from_px(double px) const
        {
            const double a = px * per_px;
            return is_nonlinear_scale(scale) ? from_axis_space(scale, a) - offset : a;
        }
    };
    const bool upright = orientation_ == BarOrientation::Vertical;
    const Axis x_axis{xscale_, x_offset_, x_per_px_};
    const Axis y_axis{yscale_, y_offset_, y_per_px_};
    const Axis across = upright ? x_axis : y_axis;
    const Axis along  = upright ? y_axis : x_axis;

    const float  hw  = drawn_width() * 0.5f;
    const float  pos = positions_[i] + layout_offset_;
    const float  side[2]{pos - hw, pos + hw};
    const float  end[2]{bar_base(i), bar_top(i)};
    const double side_px[2]{across.to_px(side[0]), across.to_px(side[1])};
    const double end_px[2]{along.to_px(end[0]), along.to_px(end[1])};
    const double thickness = side_px[1] - side_px[0];
    const double length    = std::abs(end_px[1] - end_px[0]);
    const bool   both      = ends == Rounded::Both;
    const double r         = std::min({static_cast<double>(corner_radius_) * stroke_scale_,
                                       thickness * 0.5,
                               both ? length * 0.5 : length});
    if (!(r >= 0.5) || !std::isfinite(length) || !std::isfinite(thickness))
        return false;

    struct Point
    {
        float x, y, alpha;
    };
    std::vector<Point> outline;
    const float        dim = gradient_ ? 0.45f : 1.0f;
    // As emit_filled_quad(): vertical bars dim to the right, horizontal ones downwards.
    const float alpha[2]{upright ? 1.0f : dim, upright ? dim : 1.0f};
    const auto  add = [&](float s, float e, double across_px)
    {
        const auto t = static_cast<float>((across_px - side_px[0]) / thickness);
        outline.push_back({upright ? s : e, upright ? e : s, alpha[0] + (alpha[1] - alpha[0]) * t});
    };
    // Around the bar: up side 0, over the end, down side 1.
    const int    steps  = std::clamp(static_cast<int>(std::ceil(2.2 * std::sqrt(r))), 3, 16);
    const double up     = end_px[1] >= end_px[0] ? 1.0 : -1.0;
    const auto   corner = [&](int s, int e, bool along_first)
    {
        if (e == 0 && !both)
        {
            add(side[s], end[e], side_px[s]);
            return;
        }
        const double centre_s = side_px[s] + (s == 0 ? r : -r);
        const double centre_e = end_px[e] + (e == 0 ? up : -up) * r;
        const double out_s    = s == 0 ? -r : r;
        const double out_e    = (e == 0 ? -up : up) * r;
        for (int k = 0; k <= steps; ++k)
        {
            // From the side to the end, or back.
            const int    step  = along_first ? k : steps - k;
            const double angle = 1.5707963267948966 * step / steps;
            const double s_px  = centre_s + out_s * std::cos(angle);
            const double e_px  = centre_e + out_e * std::sin(angle);
            add(step == 0 ? side[s] : static_cast<float>(across.from_px(s_px)),
                step == steps ? end[e] : static_cast<float>(along.from_px(e_px)),
                s_px);
        }
    };
    corner(0, 0, false);
    corner(0, 1, true);
    corner(1, 1, false);
    corner(1, 0, true);

    for (size_t k = 1; k + 1 < outline.size(); ++k)
        for (const Point& p : {outline[0], outline[k], outline[k + 1]})
            emit_vert(fill_verts_, p.x, p.y, p.alpha);
    outline.push_back(outline.front());
    for (const Point& p : outline)
    {
        line_x_.push_back(p.x);
        line_y_.push_back(p.y);
    }
    line_x_.push_back(NAN_BREAK);
    line_y_.push_back(NAN_BREAK);
    return true;
}

void BarSeries::rebuild_geometry()
{
    line_x_.clear();
    line_y_.clear();
    fill_verts_.clear();

    float  hw = drawn_width() * 0.5f;
    size_t n  = std::min(positions_.size(), heights_.size());

    for (size_t i = 0; i < n; ++i)
    {
        if (corner_radius_ > 0.0f && add_rounded_bar(i))
            continue;

        float pos  = positions_[i] + layout_offset_;
        float base = bar_base(i);
        float h    = bar_top(i);

        if (orientation_ == BarOrientation::Vertical)
        {
            // ── Fill: solid bar rectangle ──
            emit_filled_quad(fill_verts_, pos - hw, base, pos + hw, h, gradient_);

            // ── Outline: rectangle border ──
            line_x_.push_back(pos - hw);
            line_y_.push_back(base);
            line_x_.push_back(pos - hw);
            line_y_.push_back(h);
            line_x_.push_back(pos + hw);
            line_y_.push_back(h);
            line_x_.push_back(pos + hw);
            line_y_.push_back(base);
            line_x_.push_back(pos - hw);
            line_y_.push_back(base);
        }
        else
        {
            // ── Fill: horizontal bar ──
            emit_filled_quad_ygrad(fill_verts_, base, pos - hw, h, pos + hw, gradient_);

            // ── Outline: horizontal bar border ──
            line_x_.push_back(base);
            line_y_.push_back(pos - hw);
            line_x_.push_back(h);
            line_y_.push_back(pos - hw);
            line_x_.push_back(h);
            line_y_.push_back(pos + hw);
            line_x_.push_back(base);
            line_y_.push_back(pos + hw);
            line_x_.push_back(base);
            line_y_.push_back(pos - hw);
        }

        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// StemSeries
// ═══════════════════════════════════════════════════════════════════════════

StemSeries& StemSeries::set_data(std::span<const float> x, std::span<const float> y)
{
    x_.fresh().assign(x.begin(), x.end());
    y_.fresh().assign(y.begin(), y.end());
    dirty_ = true;
    rebuild_geometry();
    return *this;
}

void StemSeries::set_data_f64(std::span<const double> x, std::span<const double> y)
{
    const double origin = detail::choose_data_origin(x);
    set_data(std::span<const float>(detail::to_float_offsets(x, origin)),
             std::span<const float>(detail::to_float_offsets(y, 0.0)));
    x_offset_ = origin;
}

void StemSeries::rebuild_geometry()
{
    line_x_.clear();
    line_y_.clear();

    const std::vector<float>& x = stem_x();
    const std::vector<float>& y = stem_y();
    const size_t              n = std::min(x.size(), y.size());

    for (size_t i = 0; i < n; ++i)
    {
        // Vertical line from baseline to data point
        line_x_.push_back(x[i]);
        line_y_.push_back(baseline_);
        line_x_.push_back(x[i]);
        line_y_.push_back(y[i]);
        // NaN break between stems
        line_x_.push_back(NAN_BREAK);
        line_y_.push_back(NAN_BREAK);
    }
}

}   // namespace spectra
