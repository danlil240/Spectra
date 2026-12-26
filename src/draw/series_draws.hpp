#pragma once

// What a 2D series draws: primitives over its own points and fill vertices.
//
// A series module (draw/series_module.hpp) lists them once.  The renderer
// draws them from the series' uploaded buffers, the SVG / PDF export from the
// same geometry on the CPU, so a series cannot look different in the two.  How
// many of a line's points an output needs is its own business.

#include <cstdint>
#include <optional>
#include <span>
#include <spectra/color.hpp>
#include <spectra/plot_style.hpp>
#include <utility>
#include <vector>

#include "core/value_limits.hpp"
#include "data/sample_view.hpp"

namespace spectra
{

class Colormap;
class ImageSeries;

struct SeriesPrimitive
{
    enum class Kind : uint8_t
    {
        Fill,       // triangles of fill vertices [first, first + count), alpha per vertex
        Polyline,   // joined line through points [first, first + count), broken at NaN
        Markers,    // a marker at points first, first + stride, ... (`count` of them)
        Image,      // the grid of `image` over its extent, at the opacity color.a
    };
    enum class Points : uint8_t
    {
        Data,       // SeriesGeometry::x / y
        Outliers,   // SeriesGeometry::outlier_x / outlier_y
    };

    Kind     kind   = Kind::Fill;
    Points   points = Points::Data;
    uint32_t first  = 0;
    uint32_t count  = 0;
    uint32_t stride = 1;

    Color     color;         // as drawn, alpha included
    float     size = 1.0f;   // pixels: line width or marker size
    LineStyle line = LineStyle::Solid;

    // Markers.  MarkerStyle::None is the default scatter dot (a filled circle
    // with a rim that contrasts with the canvas, draw/scatter_marker.hpp).
    MarkerStyle marker = MarkerStyle::FilledCircle;
    // Inside an outlined marker, for one on a line that would run through it.
    std::optional<Color> marker_fill;
    const Colormap*      colormap  = nullptr;   // colours the points by SeriesGeometry::values
    float                value_min = 0.0f;      // colormap range
    float                value_max = 1.0f;
    bool                 flat      = false;   // all in `color`, whatever the colormap

    // Polylines and markers through all samples of a line, from the first on.
    // An output may leave out samples that make no difference to the picture:
    // those outside the view, or too many for a pixel column.
    bool             samples = false;
    data::SampleView sorted_x;                           // their x, when ascending
    DrawStyle        steps       = DrawStyle::Default;   // corners between the samples
    bool             density     = false;   // DenseLineMode::Density: fade with their number
    uint32_t         max_in_view = 0;       // draw none when more are in view (0: no limit)

    const ImageSeries* image = nullptr;

    // Only where the values are in this band (draw/limit_draws.hpp).
    std::optional<LimitBand> band;

    // What this part is, e.g. "box-median": the class of its SVG elements.
    const char* name = "";
};

class SeriesDraws
{
   public:
    void fill(const char* name, size_t first, size_t count, const Color& color)
    {
        if (count == 0)
            return;
        auto& p = add(SeriesPrimitive::Kind::Fill, name, first, count, color);
        p.size  = 0.0f;
    }

    SeriesPrimitive& polyline(const char*  name,
                              size_t       first,
                              size_t       count,
                              const Color& color,
                              float        width,
                              LineStyle    style = LineStyle::Solid)
    {
        auto& p = add(SeriesPrimitive::Kind::Polyline, name, first, count, color);
        p.size  = width;
        p.line  = style;
        return p;
    }

    SeriesPrimitive& markers(const char*  name,
                             size_t       first,
                             size_t       count,
                             const Color& color,
                             float        size,
                             MarkerStyle  marker)
    {
        auto& p  = add(SeriesPrimitive::Kind::Markers, name, first, count, color);
        p.size   = size;
        p.marker = marker;
        return p;
    }

    SeriesPrimitive& image(const char* name, const ImageSeries& image, float opacity)
    {
        auto& p = add(SeriesPrimitive::Kind::Image, name, 0, 1, Color{0.0f, 0.0f, 0.0f, opacity});
        p.image = &image;
        return p;
    }

    // Keeps the capacity: one list is reused for every series of a frame.
    void clear() { items_.clear(); }

    [[nodiscard]] std::span<const SeriesPrimitive> items() const { return items_; }

    void replace(std::vector<SeriesPrimitive> items) { items_ = std::move(items); }

   private:
    SeriesPrimitive& add(SeriesPrimitive::Kind kind,
                         const char*           name,
                         size_t                first,
                         size_t                count,
                         const Color&          color)
    {
        SeriesPrimitive& p = items_.emplace_back();
        p.kind             = kind;
        p.name             = name;
        p.first            = static_cast<uint32_t>(first);
        p.count            = static_cast<uint32_t>(count);
        p.color            = color;
        return p;
    }

    std::vector<SeriesPrimitive> items_;
};

}   // namespace spectra
