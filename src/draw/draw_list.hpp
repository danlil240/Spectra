#pragma once

// A recorded sequence of DrawSink calls.  It owns everything it refers to
// (strings, points, pixels) except the marker-series spans, which borrow the
// series' data, so it outlives the figure that produced it.
//
// DrawListRecorder records a whole export session into a DrawList; DrawList::
// replay() sends the recorded calls to any DrawSink, mapping the definition
// handles (clip rects, gradients) the recorder handed out to the ones the
// target sink returns for the same definitions.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

#include "draw/draw_sink.hpp"

namespace spectra
{

class DrawList
{
   public:
    // Move-only: recorded views point into the arena, whose chunk buffers a
    // move keeps where they are (a copy would not own them).
    DrawList()                           = default;
    DrawList(const DrawList&)            = delete;
    DrawList& operator=(const DrawList&) = delete;
    DrawList(DrawList&&) noexcept        = default;
    DrawList& operator=(DrawList&&)      = default;

    void   replay(DrawSink& out) const;   // the recorded calls, in order
    size_t size() const;                  // number of recorded calls
    size_t bytes() const;                 // approximate heap bytes held
    size_t style_count() const;           // entries in the style pool (for tests and measurements)
    bool   empty() const;
    void   clear();

   private:
    friend class DrawListRecorder;

    // Arena helpers used by the recorder: plain append (large unique strings)
    // and deduplicated intern (short class names; empty stays an empty view).
    std::string_view append(std::string_view s);
    std::string_view intern_name(std::string_view s);
    // The style pool: reuse the last pushed style when the incoming one equals
    // it (field by field), else push a copy (cls interned) and return its index.
    uint32_t record_style(const VectorStyle& s);

    // One struct per DrawSink call; the variant is the recorded call.
    // string_view members point into the arena below (stable chunk buffers).
    struct ClipRect
    {
        int    handle;   // the handle define_clip_rect() returned when recorded
        double x, y, w, h;
    };
    struct LinearGradient
    {
        int    handle;   // the handle define_linear_gradient() returned when recorded
        double x1, y1, x2, y2;
        Color  color;
        float  a0, a1;
    };
    struct Marker
    {
        int                     id;
        std::vector<MarkerPart> parts;
    };
    struct GroupBegin
    {
        uint32_t idx;   // index into the groups side vector (VectorGroup is too big for Command)
    };
    struct GroupEnd
    {
    };
    struct PathCall
    {
        int              indent;
        std::string_view d;       // points into the arena
        uint32_t         style;   // index into the style pool
    };
    struct LineCall
    {
        int      indent;
        double   x1, y1, x2, y2;
        uint32_t style;   // index into the style pool
    };
    struct PolygonCall
    {
        int      indent;
        uint32_t first;   // first point of the polygon in the points pool
        uint32_t count;
        uint32_t style;   // index into the style pool
    };
    struct CircleCall
    {
        int      indent;
        double   cx, cy, r;
        uint32_t style;   // index into the style pool
    };
    struct RectCall
    {
        int      indent;
        double   x, y, w, h, rx;
        uint32_t style;   // index into the style pool
    };
    struct MarkerRun
    {
        int      indent;
        int      marker;   // caller-chosen id, passed through unchanged
        uint32_t style;    // index into the style pool
        uint32_t first;    // first point of the run in the points pool
        uint32_t count;
    };
    struct MarkerSeriesCall
    {
        int      indent;
        int      marker;   // caller-chosen id, passed through unchanged
        uint32_t style;    // index into the style pool
        uint32_t idx;      // index into the marker_series side vector
    };
    struct ImageCall
    {
        int                  indent;
        double               x, y, w, h;
        std::vector<uint8_t> rgba;
        uint32_t             px_w, px_h;
        bool                 pixelated;
        float                opacity;
        std::string_view     cls;   // points into the arena
    };
    struct TextCall
    {
        uint32_t idx;   // index into the texts side vector (VectorText is too big for Command)
    };
    struct SkippedSeries
    {
        std::string_view type_name;   // all point into the arena
        std::string_view label;
        std::string_view reason;
    };

    using Command = std::variant<ClipRect,
                                 LinearGradient,
                                 Marker,
                                 GroupBegin,
                                 GroupEnd,
                                 PathCall,
                                 LineCall,
                                 PolygonCall,
                                 CircleCall,
                                 RectCall,
                                 MarkerRun,
                                 MarkerSeriesCall,
                                 ImageCall,
                                 TextCall,
                                 SkippedSeries>;

    std::vector<Command>                 commands;
    std::vector<std::unique_ptr<char[]>> chunks;            // arena: string data in chunks
    size_t                               chunk_used  = 0;   // bytes used in chunks.back()
    size_t                               chunk_cap   = 0;   // allocated bytes of chunks.back()
    size_t                               arena_bytes = 0;   // allocated bytes of all chunks
    std::unordered_set<std::string_view>
                             names;       // dedup index of the short names (views into chunks)
    std::string_view         last_name;   // fast path: the previous call's name
    std::vector<VectorPoint> points;      // pool: polygon and marker-run points
    std::vector<VectorStyle>
        styles;   // pool: element styles (equal consecutive ones share an entry)
    std::vector<VectorGroup>  groups;          // side vector for the group payloads
    std::vector<VectorText>   texts;           // side vector for the text payloads
    std::vector<MarkerSeries> marker_series;   // side vector for the marker-series payloads
};

// A DrawSink that appends every call to a DrawList.
class DrawListRecorder final : public DrawSink
{
   public:
    // format: what format_name() reports (the format the list will be replayed into: "SVG", "PDF").
    DrawListRecorder(DrawList& out, const char* format) : list(out), fmt(format) {}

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
    void marker_series(int                 indent,
                       int                 marker,
                       const MarkerSeries& m,
                       const VectorStyle&  s) override;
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
    void text(const VectorText& t) override;
    void note_skipped_series(std::string_view type_name,
                             std::string_view label,
                             std::string_view reason) override;
    [[nodiscard]] const char* format_name() const override;

   private:
    DrawList&   list;
    const char* fmt;
    int         next_clip = 0;   // own handles, per kind: 0, 1, 2, ...
    int         next_grad = 0;
};

}   // namespace spectra