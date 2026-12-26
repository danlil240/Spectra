#pragma once

#include <cstdint>
#include <span>
#include <spectra/color.hpp>
#include <string>
#include <vector>

namespace spectra
{

// Forward declarations for SVG / PDF export
class Figure;

class ImageExporter
{
   public:
    /// @p dpi > 0 stores the resolution (pixels per inch) in a pHYs chunk.
    static bool write_png(const std::string& path,
                          const uint8_t*     rgba_data,
                          uint32_t           width,
                          uint32_t           height,
                          float              dpi = 0.0f);

    static std::vector<uint8_t> write_png_to_memory(const uint8_t* rgba_data,
                                                    uint32_t       width,
                                                    uint32_t       height);
};

// Colours of the non-data parts of an SVG export (background, grid, axes,
// text, legend).  The defaults match the built-in "light" theme; the app fills
// this from the active theme so an export looks like the on-screen plot.
struct SvgStyle
{
    Color       background     = {0.969f, 0.980f, 1.000f, 1.0f};   ///< figure + plot area
    Color       grid_major     = {0.32f, 0.40f, 0.48f, 0.24f};
    Color       grid_minor     = {0.32f, 0.40f, 0.48f, 0.10f};
    Color       axis_line      = {0.08f, 0.16f, 0.23f, 0.78f};   ///< border, tick marks, 3D box
    Color       tick_label     = {0.125f, 0.196f, 0.278f, 1.0f};
    Color       text_primary   = {0.063f, 0.125f, 0.200f, 1.0f};   ///< titles; 'k'/'w' series remap
    Color       text_secondary = {0.200f, 0.282f, 0.373f, 1.0f};   ///< axis labels, legend text
    Color       legend_bg      = {0.973f, 0.984f, 1.000f, 1.0f};
    Color       legend_border  = {0.61f, 0.72f, 0.82f, 0.44f};
    Color       warning        = {0.478f, 0.314f, 0.0f, 1.0f};     ///< beyond a warning limit
    Color       alarm          = {0.725f, 0.110f, 0.110f, 1.0f};   ///< beyond an alarm limit
    Color       marked_range   = {0.043f, 0.361f, 0.451f, 1.0f};   ///< events without a colour
    std::string font_family    = "Inter, 'Helvetica Neue', Arial, sans-serif";

    /// Layout (legend boxes, label fitting, tick spacing) is computed with Inter's
    /// advances.  When true, each text whose glyphs Inter covers carries
    /// textLength + lengthAdjust="spacingAndGlyphs", so a viewer that sets it in a
    /// fallback font (or another font_family) still matches that layout.
    bool fit_text_length = true;

    /// Embed the glyphs of Inter the document uses (a subset TrueType font in an
    /// @font-face named "Inter"), so viewers without Inter installed render the
    /// exact face.  Off by default: it adds roughly 30-60 KB to the file.
    bool embed_font = false;

    /// Leave out the background rectangle (a transparent page).  `background`
    /// still decides the ink colours that must contrast with it.
    bool transparent_background = false;

    /// Write every series as shapes.  By default one of more than about 100,000
    /// shapes is embedded as a picture: viewers open such a file slowly or not at all.
    bool vectors_only = false;
};

class SvgExporter
{
   public:
    // Write a Figure to an SVG file. Traverses Figure→Axes→Series hierarchy
    // and emits SVG elements directly, bypassing the GPU pipeline.
    // 3D axes are projected with their camera and painter-sorted.
    // Without an SvgStyle the light-theme chrome is used, except that a
    // FigureStyle::background_override supplies the background (and dark ink
    // when that background is dark).
    static bool write_svg(const std::string& path, const Figure& figure);
    static bool write_svg(const std::string& path, const Figure& figure, const SvgStyle& style);

    // Write SVG to a string instead of a file.
    static std::string to_string(const Figure& figure);
    static std::string to_string(const Figure& figure, const SvgStyle& style);
};

// Vector PDF (1.4) export: the same drawing as SvgExporter (chrome colours from an
// SvgStyle; fit_text_length / embed_font do not apply), one page per figure at
// 96 dpi (1 px = 0.75 pt), text set in an embedded Inter subset so it stays
// selectable and searchable.  As for SVG, the caller computes each figure's layout.
class PdfExporter
{
   public:
    static bool write_pdf(const std::string& path, const Figure& figure);
    static bool write_pdf(const std::string& path, const Figure& figure, const SvgStyle& style);
    // One page per figure (in order), each with its default style.
    static bool write_pdf(const std::string& path, std::span<const Figure* const> figures);

    // The PDF document as bytes.
    static std::string to_string(const Figure& figure);
    static std::string to_string(const Figure& figure, const SvgStyle& style);
};

#ifdef SPECTRA_USE_FFMPEG
/// Encodes frames with the ffmpeg program: H.264 in .mp4, .mov and .mkv, VP9 in
/// .webm, and animated .gif.  With another codec in Config::codec any ending goes.
class VideoExporter
{
   public:
    struct Config
    {
        std::string output_path;
        uint32_t    width   = 1280;
        uint32_t    height  = 720;
        float       fps     = 60.0f;
        std::string codec   = "libx264";
        std::string pix_fmt = "yuv420p";
    };

    /// Throws std::runtime_error when the folder cannot be made or the codec
    /// does not go into a file with this ending.
    explicit VideoExporter(const Config& config);
    ~VideoExporter();

    VideoExporter(const VideoExporter&)            = delete;
    VideoExporter& operator=(const VideoExporter&) = delete;

    /// False when ffmpeg did not take the frame; the exporter is closed then.
    bool write_frame(const uint8_t* rgba_data);
    /// Waits for ffmpeg to end.  False when a frame was lost or ffmpeg failed
    /// (or is not installed): the file is then missing or broken.
    bool finish();

    bool is_open() const { return pipe_ != nullptr; }

   private:
    Config config_;
    FILE*  pipe_   = nullptr;
    bool   failed_ = false;
};
#endif   // SPECTRA_USE_FFMPEG

}   // namespace spectra
