#pragma once

// Draws what an exporter would write as shapes into a picture.  An SVG or PDF
// with hundreds of thousands of shapes opens slowly or not at all; embedded as a
// picture, the same series is a file of ordinary size.

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <spectra/figure.hpp>
#include <vector>

#include "io/vector_style.hpp"
#include "io/vector_writer.hpp"

namespace spectra
{

class RasterSink final : public DrawSink
{
   public:
    // A picture of the part `area` of the figure (figure pixels), drawn with
    // `scale` pixels for each of the figure's.
    RasterSink(const Rect& area, double scale);

    [[nodiscard]] uint32_t width() const { return width_; }
    [[nodiscard]] uint32_t height() const { return height_; }
    [[nodiscard]] double   scale() const { return scale_; }
    // RGBA8, top row first, straight alpha.
    [[nodiscard]] std::vector<uint8_t> pixels() const;

    int  define_clip_rect(double x, double y, double w, double h) override;
    int  define_linear_gradient(double       x1,
                                double       y1,
                                double       x2,
                                double       y2,
                                const Color& color,
                                float        a0,
                                float        a1) override;
    void define_marker(int id, std::span<const MarkerPart> parts) override;
    void begin_group(const VectorGroup& g) override;
    void end_group() override;
    void path(int indent, std::string_view d, const VectorStyle& s) override;
    void line(int indent, double x1, double y1, double x2, double y2, const VectorStyle& s)
        override;
    void polygon(int indent, std::span<const VectorPoint> pts, const VectorStyle& s) override;
    void circle(int indent, double cx, double cy, double r, const VectorStyle& s) override;
    void rect(int indent, double x, double y, double w, double h, double rx, const VectorStyle& s)
        override;
    void use_marker(int indent, int marker, double x, double y, const VectorStyle& s) override;
    void image(int                      indent,
               double                   x,
               double                   y,
               double                   w,
               double                   h,
               std::span<const uint8_t> rgba,
               uint32_t                 px_w,
               uint32_t                 px_h,
               bool                     pixelated,
               float                    opacity,
               std::string_view         cls) override;
    // Not drawn: a series has no text.
    void text(const VectorText&) override {}
    void note_skipped_series(std::string_view, std::string_view, std::string_view) override {}
    [[nodiscard]] const char* format_name() const override { return "picture"; }

   private:
    // Picture pixels, right and bottom excluded.
    struct Box
    {
        int x0, y0, x1, y1;
    };
    struct Gradient
    {
        double x, y;     // start, picture pixels
        double dx, dy;   // to the end, divided by its length squared
        Color  color;
        float  a0, a1;
    };
    struct Ink
    {
        Color           color;
        float           alpha    = 1.0f;
        const Gradient* gradient = nullptr;
    };
    struct Subpath
    {
        std::vector<VectorPoint> points;   // picture pixels
        bool                     closed = false;
    };
    struct Group
    {
        ResolvedStyle style;
        Box           clip;
    };
    // Coverage of a marker part around its centre, (2 * radius + 1) squared.
    struct Stamp
    {
        int                  radius = 0;
        std::vector<uint8_t> coverage;
        bool                 filled      = true;
        bool                 rim         = false;
        bool                 rim_white   = true;
        float                rim_opacity = 1.0f;
        std::optional<Color> color;
    };

    [[nodiscard]] VectorPoint to_picture(double x, double y) const
    {
        return {(x - area_.x) * scale_, (y - area_.y) * scale_};
    }
    void blend(int x, int y, const Ink& ink, float coverage);
    // Fills and strokes as SVG does: one coverage for each, however often the
    // shape covers a pixel.
    void paint(const std::vector<Subpath>& shape, const VectorStyle& s, bool can_fill);
    void begin_mask();
    void cover(int x, int y, float coverage);
    void paint_mask(const Ink& ink);
    void cover_polygons(const std::vector<Subpath>& shape);
    void cover_stroke(const std::vector<Subpath>& shape,
                      double                      width,
                      bool                        round_caps,
                      std::span<const float>      dash);
    void cover_segment(VectorPoint a, VectorPoint b, double half, bool cap_a, bool cap_b);
    const std::vector<Stamp>& stamps(int marker);

    Rect                  area_;
    double                scale_;
    uint32_t              width_;
    uint32_t              height_;
    std::vector<uint16_t> rgba_;   // premultiplied
    std::vector<uint8_t>  mask_;   // coverage of the shape being drawn
    Box                   touched_{};
    std::vector<Group>    groups_;

    std::vector<Box>                       clips_;
    std::vector<Gradient>                  gradients_;
    std::map<int, std::vector<MarkerPart>> markers_;
    std::map<int, std::vector<Stamp>>      stamps_;
};

}   // namespace spectra
