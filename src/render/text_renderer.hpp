#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "backend.hpp"
#include "core/mathtext.hpp"

namespace spectra
{

// Text alignment for draw_text calls
enum class TextAlign : uint8_t
{
    Left = 0,
    Center,
    Right,
};

enum class TextVAlign : uint8_t
{
    Top = 0,
    Middle,
    Bottom,
};

// Font size presets matching the 3 sizes used for plot text
enum class FontSize : uint8_t
{
    Tick  = 0,   // 13px — tick labels
    Label = 1,   // 14px — axis labels
    Title = 2,   // 18px — plot title
    // The same sizes in bold, not baked at init: drawn from the font of
    // TextRenderer::set_bold_font().
    TickBold  = 3,
    LabelBold = 4,
    TitleBold = 5,
    Count     = 6,
};

struct GlyphInfo
{
    float u0, v0, u1, v1;   // atlas texel coordinates (normalised to UV at flush time)
    float x_offset;         // horizontal offset from cursor to glyph left edge
    float y_offset;         // vertical offset from baseline to glyph top edge
    float x_advance;        // horizontal advance after this glyph
    float width;            // glyph bitmap width in pixels
    float height;           // glyph bitmap height in pixels
};

struct TextVertex
{
    float    x, y, z;   // screen position in pixels (z = NDC depth for 3D text, 0 for 2D)
    float    u, v;      // atlas UV
    uint32_t col;       // packed RGBA (R in low byte)
};

class TextRenderer
{
   public:
    TextRenderer();
    ~TextRenderer();

    TextRenderer(const TextRenderer&)            = delete;
    TextRenderer& operator=(const TextRenderer&) = delete;

    // Initialize: bake font atlas, create GPU resources.
    // Must be called after Backend::init().
    // font_data: pointer to TTF file data (e.g. Inter-Regular.ttf embedded bytes)
    // font_data_size: size in bytes
    bool init(Backend& backend, const uint8_t* font_data, size_t font_data_size);

    // Convenience: load TTF from file path
    bool init_from_file(Backend& backend, const std::string& ttf_path);

    // The font of bold text (see scaled_font()), copied.  Without one, or with one that
    // is no font, bold text is drawn in the font passed to init().  Call after init().
    bool set_bold_font(const uint8_t* font_data, size_t font_data_size);

    // Destroy GPU resources
    void shutdown(Backend& backend);

    // Queue text for rendering. Coordinates are in screen pixels.
    // Text is batched and drawn on flush().  `scale` draws the baked preset
    // glyphs magnified / minified (see scaled_font()); 1 draws them 1:1.
    void draw_text(const std::string& text,
                   float              x,
                   float              y,
                   FontSize           size,
                   uint32_t           color_rgba,
                   TextAlign          align  = TextAlign::Left,
                   TextVAlign         valign = TextVAlign::Top,
                   float              scale  = 1.0f);

    // Queue rotated text (angle in radians, rotated around (x,y)).  `scale`
    // as for draw_text().
    void draw_text_rotated(const std::string& text,
                           float              x,
                           float              y,
                           float              angle_rad,
                           FontSize           size,
                           uint32_t           color_rgba,
                           TextAlign          align  = TextAlign::Center,
                           TextVAlign         valign = TextVAlign::Middle,
                           float              scale  = 1.0f);

    // Clip subsequently queued 2D text to a screen-space rectangle (glyph quads
    // are cropped, so text can be partially visible).  Stays active until
    // clear_clip_rect().
    void set_clip_rect(float x0, float y0, float x1, float y1);
    void clear_clip_rect() { clip_enabled_ = false; }

    // Nearest baked preset for a requested pixel size (<= 0 maps to Label).
    static FontSize nearest_font_size(float pixel_size);

    // Pixel size (ascent - descent) a preset is baked at.
    static float preset_pixel_size(FontSize size);

    // Draw text at an arbitrary pixel size: the smallest baked preset at
    // least that large (else the largest) plus the scale to pass to
    // draw_text() / measure_text().  Glyphs drawn larger than their preset, by
    // the scale or by the pixel scale of an image, are rasterised for that size.
    struct ScaledFont
    {
        FontSize preset = FontSize::Label;
        float    scale  = 1.0f;
    };
    static ScaledFont scaled_font(float pixel_size, bool bold = false);

    // Measure text dimensions without drawing
    struct TextExtent
    {
        float width;
        float height;
    };
    TextExtent measure_text(const std::string& text, FontSize size, float scale = 1.0f) const;

    // Queue text with depth testing (for 3D labels occluded by geometry).
    // ndc_depth: depth value in [0,1] range from the 3D MVP projection.
    // `scale` as for draw_text().
    void draw_text_depth(const std::string& text,
                         float              x,
                         float              y,
                         float              ndc_depth,
                         FontSize           size,
                         uint32_t           color_rgba,
                         TextAlign          align  = TextAlign::Left,
                         TextVAlign         valign = TextVAlign::Top,
                         float              scale  = 1.0f);

    // Flush all queued text: upload vertex buffer, bind pipeline + texture, draw.
    // Must be called inside an active render pass.
    // screen_width/height: current framebuffer size (for ortho projection).
    void flush(Backend& backend, float screen_width, float screen_height);

    // Text drawn in its place among other drawings: `queued()` marks a place in the 2D
    // text, draw_until() draws the text queued before such a mark, so that what is
    // drawn after it covers it.  The rest is left for flush().  `screen_ubo` holds the
    // screen-space projection and is the uniform buffer uploaded last.  Changes the
    // bound pipeline, buffers, viewport and scissor.
    // Returns false when there was nothing to draw.
    size_t queued() const { return vertices_.size(); }
    bool   draw_until(Backend&     backend,
                      size_t       mark,
                      BufferHandle screen_ubo,
                      float        screen_width,
                      float        screen_height);

    // Flush depth-tested text (3D labels). Call after flush() or separately.
    // Uses TextDepth pipeline with depth test enabled.
    void flush_depth(Backend& backend, float screen_width, float screen_height);

    // Reset flush slot cursors for the current in-flight frame. Call once per
    // render pass before any flush() (e.g. from Renderer::begin_render_pass).
    // flight_index: backend.current_flight_frame().
    // pixel_scale: backend.pixel_scale(), for text that starts on a whole pixel.
    void begin_frame_recording(uint32_t flight_index, float pixel_scale = 1.0f);

    // Returns true if init() succeeded
    bool is_initialized() const { return initialized_; }

    // Pipeline handle (for external pipeline type registration)
    PipelineHandle pipeline() const { return text_pipeline_; }

    // Decode one UTF-8 codepoint starting at byte index i (i < text.size()).
    // Writes the codepoint (U+FFFD for malformed input) and returns the number
    // of bytes consumed (always >= 1).
    static size_t decode_utf8(std::string_view text, size_t i, uint32_t& cp);

    // True if the atlas currently contains a glyph for this codepoint at the
    // given size (does not trigger lazy loading; see resolve_glyph()).
    bool has_glyph(uint32_t cp, FontSize size = FontSize::Label) const
    {
        return fonts_[static_cast<size_t>(size)].glyphs.count(cp) != 0;
    }

    // Where a codepoint's glyph comes from once resolved.
    enum class GlyphSource : uint8_t
    {
        Primary,    // the font passed to init() (Inter)
        Fallback,   // a system fallback font (symbols / CJK), added on demand
        Missing,    // no font has it: drawn as a hollow "tofu" box
        Ignored,    // control / default-ignorable character: not drawn
    };

    // Resolve (and lazily rasterise into the atlas) the glyph for cp.
    // Glyphs not in the pre-baked set are taken from the primary font if it has
    // them, otherwise from the first fallback font that does (see
    // font_fallback.hpp), otherwise a tofu box is used.  New glyphs are uploaded
    // on the next flush().  Not thread-safe: call from the render thread only.
    GlyphSource resolve_glyph(uint32_t cp, FontSize size = FontSize::Label) const;

    // Override the fallback font files (in priority order).  An empty list
    // disables fallback fonts.  Without a call, system fonts are discovered on
    // the first glyph the primary font lacks (discover_fallback_fonts()).
    void set_fallback_font_paths(std::vector<std::string> paths);

    // Current atlas dimensions in texels (the atlas grows in height on demand).
    uint32_t atlas_width() const { return atlas_width_; }
    uint32_t atlas_height() const { return atlas_height_; }

   private:
    // Per-font-size glyph data
    struct FontData
    {
        float                                   pixel_size  = 0.0f;
        float                                   ascent      = 0.0f;
        float                                   descent     = 0.0f;
        float                                   line_height = 0.0f;
        float                                   em_pixels   = 0.0f;   // primary font em size
        std::unordered_map<uint32_t, GlyphInfo> glyphs;               // codepoint -> glyph
        std::unordered_set<uint32_t>            fallback_cps;         // glyphs from fallback fonts
        std::unordered_set<uint32_t>            missing_cps;          // resolved to tofu / ignored
        std::vector<uint32_t>                   lazy_cps;             // added after init()
        GlyphInfo                               tofu{};               // hollow missing-glyph box
        bool                                    has_tofu = false;
    };

    // Lazily-populated glyph cache: measure_text() is const but may rasterise
    // new glyphs, so the cache and the CPU-side atlas are mutable.
    mutable FontData fonts_[static_cast<size_t>(FontSize::Count)];

    // Glyph lookup: cached, lazily rasterised, or the tofu box.  Returns
    // nullptr only for characters that are not drawn at all (controls).
    const GlyphInfo* glyph_for(size_t size_index, uint32_t cp) const;
    bool             rasterize_glyph(size_t         size_index,
                                     uint32_t       cp,
                                     const uint8_t* font_data,
                                     float          pack_size,
                                     int            face_index = 0) const;
    // The glyph as drawn at `scale`: sized for it, and from a bitmap for its size
    // in framebuffer pixels when the preset's one would be enlarged.
    GlyphInfo drawn_glyph(size_t size_index, uint32_t cp, const GlyphInfo& base, float scale);
    // Bitmap of a glyph `px` framebuffer pixels high; offsets and size in those pixels.
    bool rasterize_sharp_glyph(size_t size_index, uint32_t cp, int px, GlyphInfo& out);
    // Makes room for other sizes when most of the sharp glyphs are not in use.
    void recycle_sharp_glyphs();
    bool add_tofu_glyph(size_t size_index);
    bool alloc_atlas_rect(int w, int h, int& out_x, int& out_y) const;
    bool upload_atlas(Backend& backend);
    void prepare_atlas(Backend& backend);

    // Primary font bytes, parsed font info and fallback chain (pimpl keeps
    // stb_truetype out of this header).
    struct GlyphSources;
    std::unique_ptr<GlyphSources> sources_;

    // Atlas: CPU copy (single channel) plus GPU texture.  Glyphs are added
    // with a simple shelf packer below the pre-baked region; the atlas grows
    // in height (up to MAX_ATLAS_HEIGHT) when full.
    static constexpr uint32_t    MAX_ATLAS_HEIGHT = 4096;
    TextureHandle                atlas_texture_;
    uint32_t                     atlas_tex_width_  = 0;   // size of atlas_texture_
    uint32_t                     atlas_tex_height_ = 0;
    mutable uint32_t             atlas_width_      = 0;
    mutable uint32_t             atlas_height_     = 0;
    mutable std::vector<uint8_t> atlas_bitmap_;
    mutable int                  shelf_x_      = 0;
    mutable int                  shelf_y_      = 0;
    mutable int                  shelf_h_      = 0;
    mutable bool                 atlas_dirty_  = false;
    int                          baked_bottom_ = 0;   // the shelves start here

    // Glyphs rasterised for one size in framebuffer pixels (key: size, codepoint).
    struct SharpGlyph
    {
        GlyphInfo glyph{};   // zero width: no room, the preset's bitmap is used
        uint64_t  used_in_frame = 0;
    };
    static constexpr int SHARP_ATLAS_ROWS = 3072;   // the rest is for new glyphs
    std::unordered_map<uint64_t, SharpGlyph> sharp_glyphs_;
    bool                                     sharp_full_ = false;

    // Replaced atlas textures still referenced by in-flight frames.
    struct RetiredTexture
    {
        TextureHandle handle;
        uint64_t      retired_at_frame = 0;
    };
    std::vector<RetiredTexture> retired_textures_;
    uint64_t                    frame_serial_ = 0;

    // Text pipelines
    PipelineHandle text_pipeline_;
    PipelineHandle text_depth_pipeline_;   // depth-tested variant for 3D labels

    // Vertex batches
    std::vector<TextVertex> vertices_;         // 2D text (no depth test)
    std::vector<TextVertex> depth_vertices_;   // 3D text (depth-tested)
    std::vector<TextVertex> upload_scratch_;

    // 2D text of this flush that is drawn or uploaded already (see draw_until()).
    size_t        drawn_       = 0;   // vertices_ before this one are drawn
    size_t        upload_base_ = 0;   // [upload_base_, upload_end_) is in upload_slot_
    size_t        upload_end_  = 0;
    uint32_t      upload_slot_ = 0;
    TextureHandle upload_atlas_;   // the atlas its texture coordinates are for

    // Vertex buffers: partitioned by swapchain flight frame, then by flush index.
    // Split-pane rendering flushes text once per pane (×2 for depth + 2D) within
    // a single command buffer; each flush needs its own slot so uploads do not
    // overwrite draws still in the same submission.  Slots are NOT reused until
    // the matching flight frame completes (see begin_frame_recording).
    static constexpr uint32_t MAX_TEXT_FLUSHES_PER_FRAME = 20;   // 10 panes × 2 flushes
    static constexpr uint32_t TEXT_FLIGHT_FRAMES         = MAX_FRAMES_IN_FLIGHT;
    static constexpr uint32_t TEXT_BUFFER_SLOTS = MAX_TEXT_FLUSHES_PER_FRAME * TEXT_FLIGHT_FRAMES;
    BufferHandle              vertex_buffer_[TEXT_BUFFER_SLOTS];
    size_t                    vertex_buffer_capacity_[TEXT_BUFFER_SLOTS] = {};
    BufferHandle              depth_vertex_buffer_[TEXT_BUFFER_SLOTS];
    size_t                    depth_vertex_buffer_capacity_[TEXT_BUFFER_SLOTS] = {};
    float                     pixel_scale_                                     = 1.0f;
    uint32_t                  flush_slot_base_ = 0;   // flight_index * MAX_TEXT_FLUSHES_PER_FRAME
    uint32_t                  flush_cursor_    = 0;   // per-frame flush count (2D text)
    uint32_t                  depth_flush_cursor_ = 0;   // per-frame flush count (3D text)

    // UBO for screen-space ortho projection
    BufferHandle text_ubo_;

    bool initialized_ = false;

    // Optional clip rectangle for 2D text (screen pixels).
    bool  clip_enabled_ = false;
    float clip_x0_      = 0.0f;
    float clip_y0_      = 0.0f;
    float clip_x1_      = 0.0f;
    float clip_y1_      = 0.0f;

    // Appends the part of a turned glyph quad that is inside the clip rectangle.
    void append_clipped_quad(std::vector<TextVertex>&         target,
                             const std::array<TextVertex, 4>& quad) const;

    // Helper: append quad vertices for a single glyph
    void append_glyph(std::vector<TextVertex>& target,
                      const GlyphInfo&         g,
                      float                    cursor_x,
                      float                    cursor_y,
                      float                    z,
                      uint32_t                 color,
                      float                    cos_a   = 1.0f,
                      float                    sin_a   = 0.0f,
                      float                    pivot_x = 0.0f,
                      float                    pivot_y = 0.0f);

    // Moves text that is level or upright so that its first glyph's origin (x, y),
    // turned about the pivot, is on a whole pixel: a label then looks the same
    // wherever it is.
    void start_on_pixel(float& pivot_x,
                        float& pivot_y,
                        float& x,
                        float& y,
                        float  cos_a,
                        float  sin_a) const;

    // Internal: the vertices from `first` on, into a vertex buffer
    void upload_vertices(Backend&                       backend,
                         const std::vector<TextVertex>& verts,
                         size_t                         first,
                         BufferHandle&                  vb,
                         size_t&                        vb_capacity);
    // Internal: the screen-space projection, into text_ubo_
    void upload_projection(Backend& backend, float screen_width, float screen_height);
    // Internal: draw vertices of an uploaded buffer with a given pipeline
    void draw_vertices(Backend&       backend,
                       PipelineHandle pipeline,
                       BufferHandle   ubo,
                       TextureHandle  atlas,
                       BufferHandle   vb,
                       size_t         first,
                       size_t         count,
                       float          screen_width,
                       float          screen_height);
    // Internal: 2D text up to `mark` that is not drawn yet, uploaded when needed.
    // Returns false when there is none, or no buffer left for it in this frame.
    bool upload_queued(Backend& backend, size_t mark);

    // Mathtext ("$\\alpha_1$", see core/mathtext.hpp): runs laid out at preset `size`
    // times `scale`.  `width` / `height` are the text box (the line height grown by any
    // script overhang); `baseline` is the baseline's offset from the box top.
    struct MathLayout
    {
        std::vector<mathtext::Run> runs;
        float                      width    = 0.0f;
        float                      height   = 0.0f;
        float                      baseline = 0.0f;
    };
    MathLayout layout_math(const std::string& text, FontSize size, float scale) const;

    // Queues mathtext glyphs (draw_text / draw_text_rotated / draw_text_depth when the
    // text contains a '$').  Rotation is about (x, y).
    void queue_math_text(std::vector<TextVertex>& target,
                         const std::string&       text,
                         float                    x,
                         float                    y,
                         float                    z,
                         FontSize                 size,
                         uint32_t                 color,
                         TextAlign                align,
                         TextVAlign               valign,
                         float                    scale,
                         float                    cos_a = 1.0f,
                         float                    sin_a = 0.0f);

    // Helper: get font data for a size
    const FontData& font(FontSize s) const { return fonts_[static_cast<size_t>(s)]; }
};

}   // namespace spectra
