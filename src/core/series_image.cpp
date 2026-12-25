#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <spectra/series_image.hpp>
#include <stdexcept>

#include "contour.hpp"
#include "data_origin.hpp"
#include "image_colormap.hpp"

namespace spectra
{

namespace
{

// Generations are unique across all series (not per series), so a series
// allocated at the address of a destroyed one never matches its stale GPU
// textures.
uint64_t next_generation()
{
    static std::atomic<uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

std::vector<float> sorted_finite_unique(std::vector<float> v)
{
    v.erase(std::remove_if(v.begin(), v.end(), [](float f) { return !std::isfinite(f); }), v.end());
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

}   // namespace

// ─── ImageSeries ────────────────────────────────────────────────────────────

ImageSeries::ImageSeries()
{
    set_show_in_legend(false);
    data_generation_ = next_generation();
    lut_generation_  = next_generation();
}

ImageSeries::ImageSeries(std::span<const float> values, size_t cols, size_t rows) : ImageSeries()
{
    set_data(values, cols, rows);
}

ImageSeries& ImageSeries::set_data(std::span<const float> values, size_t cols, size_t rows)
{
    if (values.size() != cols * rows)
        throw std::invalid_argument("ImageSeries::set_data: values.size() must equal cols * rows");
    values_.fresh().assign(values.begin(), values.end());
    cols_     = cols;
    rows_     = rows;
    channels_ = 1;
    if (!extent_set_)
    {
        // Unit cells centred on integer coordinates (or nodes on integers).
        const double h = node_aligned_ ? 0.0 : 0.5;
        x0_            = -h;
        x1_            = static_cast<double>(cols) - 1.0 + h;
        y0_            = -h;
        y1_            = static_cast<double>(rows) - 1.0 + h;
    }
    recompute_data_range();
    data_generation_ = next_generation();
    dirty_           = true;
    return *this;
}

ImageSeries& ImageSeries::set_rgba(std::span<const float> pixels,
                                   size_t                 cols,
                                   size_t                 rows,
                                   int                    channels)
{
    if (channels != 3 && channels != 4)
        throw std::invalid_argument("ImageSeries::set_rgba: channels must be 3 or 4");
    const auto ch = static_cast<size_t>(channels);
    if (pixels.size() != cols * rows * ch)
        throw std::invalid_argument(
            "ImageSeries::set_rgba: pixels.size() must equal cols * rows * channels");
    // Reuse set_data for the size bookkeeping, then store RGBA.
    std::vector<float> rgba(cols * rows * 4);
    for (size_t i = 0; i < cols * rows; ++i)
    {
        for (size_t c = 0; c < 3; ++c)
            rgba[i * 4 + c] = std::clamp(pixels[i * ch + c], 0.0f, 1.0f);
        rgba[i * 4 + 3] = ch == 4 ? std::clamp(pixels[i * ch + 3], 0.0f, 1.0f) : 1.0f;
    }
    std::vector<float> dummy(cols * rows, 0.0f);
    set_data(dummy, cols, rows);
    values_.fresh() = std::move(rgba);
    channels_       = 4;
    return *this;
}

void ImageSeries::recompute_data_range()
{
    float lo  = std::numeric_limits<float>::max();
    float hi  = std::numeric_limits<float>::lowest();
    bool  any = false;
    for (float v : values_.get())
    {
        if (!std::isfinite(v))
            continue;
        lo  = std::min(lo, v);
        hi  = std::max(hi, v);
        any = true;
    }
    data_min_ = any ? lo : 0.0f;
    data_max_ = any ? hi : 1.0f;
}

ImageSeries& ImageSeries::clear_extent()
{
    extent_set_ = false;
    if (empty())
    {
        x0_ = y0_ = -0.5;
        x1_ = y1_ = 0.5;
    }
    else
    {
        const double h = node_aligned_ ? 0.0 : 0.5;
        x0_            = -h;
        x1_            = static_cast<double>(cols_) - 1.0 + h;
        y0_            = -h;
        y1_            = static_cast<double>(rows_) - 1.0 + h;
    }
    dirty_ = true;
    return *this;
}

ImageSeries& ImageSeries::extent(double x0, double x1, double y0, double y1)
{
    x0_         = x0;
    x1_         = x1;
    y0_         = y0;
    y1_         = y1;
    extent_set_ = true;
    dirty_      = true;
    return *this;
}

ImageSeries& ImageSeries::colormap(ColormapType cm)
{
    return colormap(Colormap(cm, colormap_.is_reversed()));
}

ImageSeries& ImageSeries::colormap(const Colormap& cm)
{
    colormap_       = cm;
    lut_generation_ = next_generation();
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::colormap_reversed(bool reversed)
{
    return colormap(colormap_.reversed(reversed));
}

ImageSeries& ImageSeries::colormap_range(float vmin, float vmax)
{
    range_min_ = vmin;
    range_max_ = vmax;
    range_set_ = true;
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::clear_colormap_range()
{
    range_set_ = false;
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::interpolation(ImageInterpolation mode)
{
    interpolation_ = mode;
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::origin(ImageOrigin o)
{
    origin_ = o;
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::node_aligned(bool on)
{
    if (node_aligned_ == on)
        return *this;
    node_aligned_ = on;
    if (!extent_set_ && !empty())
    {
        const double h = on ? 0.0 : 0.5;
        x0_            = -h;
        x1_            = static_cast<double>(cols_) - 1.0 + h;
        y0_            = -h;
        y1_            = static_cast<double>(rows_) - 1.0 + h;
    }
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::levels(std::vector<float> levels)
{
    levels_ = sorted_finite_unique(std::move(levels));
    if (levels_.size() < 2)
        levels_.clear();
    lut_generation_ = next_generation();
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::show_values(bool on, int decimals)
{
    show_values_    = on;
    value_decimals_ = std::clamp(decimals, 0, 9);
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::x_categories(std::vector<std::string> names)
{
    x_categories_ = std::move(names);
    dirty_.restyle();
    return *this;
}

ImageSeries& ImageSeries::y_categories(std::vector<std::string> names)
{
    y_categories_ = std::move(names);
    dirty_.restyle();
    return *this;
}

float ImageSeries::vmin() const
{
    if (!levels_.empty())
        return levels_.front();
    return range_set_ ? range_min_ : data_min_;
}

float ImageSeries::vmax() const
{
    if (!levels_.empty())
        return levels_.back();
    return range_set_ ? range_max_ : data_max_;
}

void ImageSeries::cell_center(size_t col, size_t row, double& x, double& y) const
{
    const size_t drow = (origin_ == ImageOrigin::Upper && rows_ > 0) ? rows_ - 1 - row : row;
    if (node_aligned_)
    {
        const double dx = cols_ > 1 ? (x1_ - x0_) / static_cast<double>(cols_ - 1) : 0.0;
        const double dy = rows_ > 1 ? (y1_ - y0_) / static_cast<double>(rows_ - 1) : 0.0;
        x               = x0_ + static_cast<double>(col) * dx;
        y               = y0_ + static_cast<double>(drow) * dy;
        return;
    }
    const double dx = cols_ > 0 ? (x1_ - x0_) / static_cast<double>(cols_) : 0.0;
    const double dy = rows_ > 0 ? (y1_ - y0_) / static_cast<double>(rows_) : 0.0;
    x               = x0_ + (static_cast<double>(col) + 0.5) * dx;
    y               = y0_ + (static_cast<double>(drow) + 0.5) * dy;
}

bool ImageSeries::cell_at(double x, double y, size_t& col, size_t& row) const
{
    if (empty() || x1_ == x0_ || y1_ == y0_)
        return false;
    const double u = (x - x0_) / (x1_ - x0_);
    const double v = (y - y0_) / (y1_ - y0_);
    if (!(u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0))
        return false;
    auto index = [this](double f, size_t n)
    {
        if (node_aligned_)
            return static_cast<size_t>(std::lround(f * static_cast<double>(n - 1)));
        return std::min(static_cast<size_t>(f * static_cast<double>(n)), n - 1);
    };
    col               = index(u, cols_);
    const size_t drow = index(v, rows_);
    row               = origin_ == ImageOrigin::Upper ? rows_ - 1 - drow : drow;
    return true;
}

std::optional<float> ImageSeries::value_at(double x, double y) const
{
    size_t col = 0;
    size_t row = 0;
    if (is_rgba() || !cell_at(x, y, col, row))
        return std::nullopt;
    return values_.get()[row * cols_ + col];
}

Color ImageSeries::color_for_value(float v) const
{
    if (!std::isfinite(v))
        return {0.0f, 0.0f, 0.0f, 0.0f};
    const float t = image_colormap::normalized(v, vmin(), vmax());
    if (!levels_.empty() && (t < -image_colormap::BAND_EPS || t > 1.0f + image_colormap::BAND_EPS))
        return {0.0f, 0.0f, 0.0f, 0.0f};
    const auto lut = image_colormap::build_lut(colormap_, levels_);
    return image_colormap::lut_color(lut, image_colormap::lut_index(t, lut.size() / 4));
}

// ─── ContourSeries ──────────────────────────────────────────────────────────

ContourSeries::ContourSeries()
{
    set_show_in_legend(false);
}

ContourSeries::ContourSeries(std::span<const float> z, size_t cols, size_t rows) : ContourSeries()
{
    set_data(z, cols, rows);
}

ContourSeries& ContourSeries::set_data(std::span<const float> z, size_t cols, size_t rows)
{
    if (z.size() != cols * rows)
        throw std::invalid_argument("ContourSeries::set_data: z.size() must equal cols * rows");
    z_.fresh().assign(z.begin(), z.end());
    cols_ = cols;
    rows_ = rows;
    if (explicit_coords_ && (xs_.size() != cols || ys_.size() != rows))
        explicit_coords_ = false;
    reset_coordinates();
    rebuild_geometry();
    dirty_ = true;
    return *this;
}

void ContourSeries::reset_coordinates()
{
    if (explicit_coords_)
        return;
    auto fill = [](std::vector<float>& out, double& origin, size_t n, double a, double b)
    {
        std::vector<double> nodes(n, a);
        for (size_t i = 1; i < n; ++i)
            nodes[i] = a + (b - a) * static_cast<double>(i) / static_cast<double>(n - 1);
        origin = detail::choose_data_origin(nodes);
        out    = detail::to_float_offsets(nodes, origin);
    };
    if (extent_set_)
    {
        fill(xs_, x_origin_, cols_, ex0_, ex1_);
        fill(ys_, y_origin_, rows_, ey0_, ey1_);
    }
    else
    {
        fill(xs_, x_origin_, cols_, 0.0, cols_ > 0 ? static_cast<double>(cols_) - 1.0 : 0.0);
        fill(ys_, y_origin_, rows_, 0.0, rows_ > 0 ? static_cast<double>(rows_) - 1.0 : 0.0);
    }
}

ContourSeries& ContourSeries::extent(double x0, double x1, double y0, double y1)
{
    ex0_             = x0;
    ex1_             = x1;
    ey0_             = y0;
    ey1_             = y1;
    extent_set_      = true;
    explicit_coords_ = false;
    reset_coordinates();
    rebuild_geometry();
    dirty_ = true;
    return *this;
}

ContourSeries& ContourSeries::set_coordinates(std::span<const float> x, std::span<const float> y)
{
    return set_nodes({x.begin(), x.end()}, {y.begin(), y.end()}, 0.0, 0.0);
}

ContourSeries& ContourSeries::set_coordinates(std::span<const double> x, std::span<const double> y)
{
    const double x0 = detail::choose_data_origin(x);
    const double y0 = detail::choose_data_origin(y);
    return set_nodes(detail::to_float_offsets(x, x0), detail::to_float_offsets(y, y0), x0, y0);
}

ContourSeries& ContourSeries::set_nodes(std::vector<float> x,
                                        std::vector<float> y,
                                        double             x_origin,
                                        double             y_origin)
{
    if (x.size() != cols_ || y.size() != rows_)
        throw std::invalid_argument(
            "ContourSeries::set_coordinates: sizes must match the grid (cols, rows)");
    xs_              = std::move(x);
    ys_              = std::move(y);
    x_origin_        = x_origin;
    y_origin_        = y_origin;
    explicit_coords_ = true;
    rebuild_geometry();
    dirty_ = true;
    return *this;
}

ContourSeries& ContourSeries::levels(int n)
{
    level_count_ = std::max(1, n);
    explicit_levels_.clear();
    rebuild_geometry();
    dirty_.restyle();
    return *this;
}

ContourSeries& ContourSeries::levels(std::vector<float> values)
{
    explicit_levels_ = sorted_finite_unique(std::move(values));
    rebuild_geometry();
    dirty_.restyle();
    return *this;
}

ContourSeries& ContourSeries::colormap(ColormapType cm)
{
    return colormap(Colormap(cm, colormap_.is_reversed()));
}

ContourSeries& ContourSeries::colormap(const Colormap& cm)
{
    colormap_ = cm;
    dirty_.restyle();
    return *this;
}

ContourSeries& ContourSeries::colormap_reversed(bool reversed)
{
    return colormap(colormap_.reversed(reversed));
}

ContourSeries& ContourSeries::clear_colormap_range()
{
    range_set_ = false;
    dirty_.restyle();
    return *this;
}

ContourSeries& ContourSeries::clear_extent()
{
    extent_set_ = false;
    if (!explicit_coords_)
        reset_coordinates();
    rebuild_geometry();
    dirty_ = true;
    return *this;
}

ContourSeries& ContourSeries::colormap_range(float vmin, float vmax)
{
    range_min_ = vmin;
    range_max_ = vmax;
    range_set_ = true;
    dirty_.restyle();
    return *this;
}

float ContourSeries::vmin() const
{
    if (range_set_)
        return range_min_;
    return level_values_.empty() ? 0.0f : level_values_.front();
}

float ContourSeries::vmax() const
{
    if (range_set_)
        return range_max_;
    return level_values_.empty() ? 1.0f : level_values_.back();
}

Color ContourSeries::level_color(float level) const
{
    return image_colormap::sample(colormap_, image_colormap::normalized(level, vmin(), vmax()));
}

void ContourSeries::rebuild_geometry()
{
    std::vector<float>& line_x = line_x_.fresh();
    std::vector<float>& line_y = line_y_.fresh();
    line_x.clear();
    line_y.clear();
    level_ranges_.clear();
    level_values_.clear();
    if (cols_ < 2 || rows_ < 2)
        return;

    if (!explicit_levels_.empty())
    {
        level_values_ = explicit_levels_;
    }
    else
    {
        float lo  = std::numeric_limits<float>::max();
        float hi  = std::numeric_limits<float>::lowest();
        bool  any = false;
        for (float v : z_.get())
        {
            if (!std::isfinite(v))
                continue;
            lo  = std::min(lo, v);
            hi  = std::max(hi, v);
            any = true;
        }
        if (any)
            level_values_ = contour::auto_levels(lo, hi, level_count_, false);
    }

    // Fractional grid index -> node coordinate (linear between nodes).
    auto coord = [](const std::vector<float>& nodes, float f)
    {
        const auto   n  = nodes.size();
        const double fi = std::clamp(static_cast<double>(f), 0.0, static_cast<double>(n - 1));
        const auto   i0 = std::min(static_cast<size_t>(fi), n - 2);
        const double t  = fi - static_cast<double>(i0);
        return static_cast<float>(nodes[i0] + t * (nodes[i0 + 1] - nodes[i0]));
    };

    constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
    for (float level : level_values_)
    {
        LevelRange range;
        range.level       = level;
        range.first_point = line_x.size();
        for (const auto& pl : contour::trace(z_.get(), cols_, rows_, level))
        {
            for (size_t i = 0; i < pl.x.size(); ++i)
            {
                line_x.push_back(coord(xs_, pl.x[i]));
                line_y.push_back(coord(ys_, pl.y[i]));
            }
            line_x.push_back(NaN);
            line_y.push_back(NaN);
        }
        range.point_count = line_x.size() - range.first_point;
        if (range.point_count > 0)
            level_ranges_.push_back(range);
    }
}

}   // namespace spectra
