#pragma once

#include <spectra/figure.hpp>
#include <spectra/axes.hpp>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <spectra/series_shapes3d.hpp>

#include "backend.hpp"
#include "data/line_decimation.hpp"
#include "data/line_density.hpp"
#include "data/sample_view.hpp"
#include "draw/axes3d_view.hpp"
#include "draw/data_map.hpp"
#include "draw/series3d_module.hpp"
#include "draw/series_module.hpp"
#include "gpu_command_list.hpp"
#include "line_geometry.hpp"
#include "pixel_scale.hpp"
#include "series_type_registry.hpp"
#include "shape3d_sort.hpp"
#include "text_fit.hpp"
#include "text_renderer.hpp"

// Forward declarations
namespace spectra
{
class Axes3D;
class SeriesLooks;
struct SeriesLook;
}   // namespace spectra

namespace spectra::ui
{
class PlotTheme;
struct ThemeColors;
enum class CVDType;
}   // namespace spectra::ui

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace spectra
{

// Draw range (in segments and points) for a 2D polyline SSBO.
struct LineDrawRange
{
    uint32_t first_seg = 0;
    uint32_t seg_count = 0;
    uint32_t first_pt  = 0;
    uint32_t pt_count  = 0;
};

// Compute which segments/points of a polyline to draw.
//   x          — series-local x values.
//   n          — number of points actually present on the GPU; clamped to x.size().
//   x_sorted   — whether x is monotonically non-decreasing (enables culling).
//   cull       — whether to cull to [local_x_min, local_x_max].
//   local_x_*  — visible x range in series-local coordinates (absolute - x_offset).
// Without culling (or when the range is degenerate) every point/segment is drawn.
// The result never references indices >= min(n, x.size()).
LineDrawRange compute_line_draw_range(const data::SampleView& x,
                                      size_t                  n,
                                      bool                    x_sorted,
                                      bool                    cull,
                                      double                  local_x_min,
                                      double                  local_x_max);

// The `n` to pass to compute_line_draw_range for a line: how many of the
// line's data points the draw range may cover.  A plain line has its points
// in the ssbo, so `n` is bounded by what was uploaded.  An M4-decimated line
// holds only the kept vertices (far fewer than its points) while the range is
// still found in data-point space, so `n` is the line's point count.  The same
// goes for a line of which only a part is uploaded.
size_t line_draw_point_limit(size_t point_count, size_t uploaded_count, bool partial);

// Layout size and pixel scale for exporting a figure at export_width x export_height.
// An export larger than the figure is a HiDPI export: the figure keeps (about) its own
// layout size and everything is drawn pixel_scale times larger, so line widths, markers
// and text keep their proportions.  An export at or below the figure size re-lays the
// figure out at the export size with pixel_scale 1 (text stays legible in thumbnails).
// When the aspect ratios differ the smaller of the two ratios is used.
struct ExportViewport
{
    uint32_t layout_width  = 0;
    uint32_t layout_height = 0;
    float    pixel_scale   = 1.0f;
};
// Convert an RGBA8 image drawn onto transparent black (premultiplied colour)
// to straight alpha, as PNG expects.  Opaque and fully transparent pixels are
// left as they are.
void unpremultiply_rgba(uint8_t* rgba, size_t pixel_count);

ExportViewport compute_export_viewport(uint32_t figure_width,
                                       uint32_t figure_height,
                                       uint32_t export_width,
                                       uint32_t export_height);

// Light direction (data space) that the 3D surface and mesh shaders receive for
// `axes`.  Zero when lighting is disabled: the shaders then draw the flat base
// colour.  Otherwise the axes' light_dir(), or a default direction when that is
// (near) zero, so a zero vector always means "unlit".
// LightMode::Headlight: the direction towards the camera, expressed in data
// space (the shaders apply the model matrix to it).
vec3 shader_light_dir(const Axes3D& axes);

class Renderer
{
   public:
    explicit Renderer(Backend& backend, const ui::PlotTheme& theme);
    ~Renderer() noexcept;

    Renderer(const Renderer&)            = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Initialize pipelines for all series types
    bool init();

    // Render a complete figure including its text (starts and ends its own render pass)
    void render_figure(Figure& figure);

    // Split render pass management: call begin, then render_figure_content,
    // then optionally render ImGui, then end.
    void begin_render_pass();
    void begin_render_pass(const Color& clear_color);
    void render_figure_content(Figure& figure);
    // `looks`: how this view shows the series (null: as they are).
    void render_figure_content(Figure& figure, const SeriesLooks* looks);
    void end_render_pass();

    // Upload series data to GPU if dirty
    void upload_series_data(Series& series);
    // Upload series data relative to a double-precision origin (camera-relative rendering).
    // Subtracts (origin_x, origin_y) from each data point in double before converting to float.
    // The origin is in axis space: for log scales, x/y are mapped through
    // to_axis_space() (core/axis_scale.hpp) before the origin is subtracted.
    void upload_series_data(Series&   series,
                            double    origin_x,
                            double    origin_y,
                            ScaleType xscale = ScaleType::Linear,
                            ScaleType yscale = ScaleType::Linear);

   private:
    // keep_origin: the points of the last upload may stay in the buffer, with the
    // origin they were uploaded for, when the series only got more points.
    void upload_series_data(Series&   series,
                            double    origin_x,
                            double    origin_y,
                            ScaleType xscale,
                            ScaleType yscale,
                            bool      keep_origin);

   public:
    // Notify the renderer that a Series object is about to be destroyed.
    // Moves its GPU resources into a deferred-deletion queue so they are
    // not freed while the GPU is still using them.
    void notify_series_removed(const Series* series);

    // The series-removed callback render_figure_content() installs on axes
    // that have none: it frees only the series' GPU data.  A window replaces
    // it with one that also drops UI references to the series (data tips,
    // hover state), so is_series_removed_fallback() tells the two apart.
    struct SeriesRemovedFallback
    {
        Renderer* renderer = nullptr;
        void      operator()(const Series* s) const { renderer->notify_series_removed(s); }
    };
    static bool is_series_removed_fallback(const AxesBase::SeriesRemovedCallback& cb)
    {
        return cb.target<SeriesRemovedFallback>() != nullptr;
    }

    // Notify the renderer that an AxesBase object is about to be destroyed.
    // Immediately destroys its GPU buffers (grid, bbox, ticks, arrows) and
    // removes its entry from axes_gpu_data_, preventing stale pointer reuse
    // when the allocator recycles the address for a new AxesBase.
    void notify_axes_removed(const AxesBase* axes);

    // An axes this renderer drew is being destroyed (AxesBase destroyed
    // callback, installed when the axes is first drawn): frees its buffers
    // and those of the series still in it.  Covers closed figures, removed
    // subplots and a right Y axis (twinx) dropped from the undo history.
    void notify_axes_destroyed(const AxesBase* axes);

    // True while GPU buffers are kept for @p axes (tests).
    bool has_axes_gpu_data(const AxesBase* axes) const { return axes_gpu_data_.count(axes) != 0; }
    bool has_series_gpu_data(const Series* series) const
    {
        return series_gpu_data_.count(series) != 0;
    }

    // Notify the renderer that a Figure object is about to be destroyed.
    // Immediately destroys its per-figure overlay GPU buffers and removes
    // the entry from figure_gpu_data_, preventing stale pointer reuse.
    void notify_figure_removed(const Figure* figure);

    // Flush the deferred-deletion queue.  Call this at a point where the
    // GPU is guaranteed to have finished all previously submitted work
    // (e.g. right after begin_frame / fence wait).
    void flush_pending_deletions();
    // The same for everything in the queue: no more frames may follow soon.
    void flush_all_deletions()
    {
        for (uint32_t i = 0; i < DELETION_RING_SIZE; ++i)
            flush_pending_deletions();
    }

    Backend& backend() { return backend_; }

    // Text renderer for Vulkan-based plot text
    TextRenderer&       text_renderer() { return text_renderer_; }
    const TextRenderer& text_renderer() const { return text_renderer_; }

    // Queue all plot text (tick labels, axis labels, titles) for a figure.
    // Uses Vulkan TextRenderer — no ImGui dependency.
    // Must be called after render_figure_content() and before render_text().
    void render_plot_text(Figure& figure);

    // Labels ellipsized by render_plot_text() since the last begin_render_pass().
    const std::vector<TruncatedTextRegion>& truncated_text_regions() const
    {
        return truncated_text_regions_;
    }

    // Titles and axis labels of 2D axes drawn by render_plot_text() since the
    // last begin_render_pass() (double-click edits them in place).
    const std::vector<PlotLabelRegion>& plot_label_regions() const { return plot_label_regions_; }

    // Render screen-space plot geometry (2D grid, border, tick marks).
    // Uses Vulkan grid pipeline with a screen-space ortho projection.
    // 3D arrows are rendered inside render_axes() with depth testing.
    void render_plot_geometry(Figure& figure);
    // 2D grid lines (screen-space), drawn before the series so data covers them.
    void render_grid_2d(Figure& figure);
    // The bands of Axes::marked_ranges(), below the grid.  Their names: render_plot_text().
    void render_marked_ranges(Figure& figure);
    // The strips of state series, between the grid and the other series.
    void render_state_strips(Figure& figure);
    // Text-annotation arrows of one 2D axes (screen-space, called by render_plot_geometry).
    void render_annotation_arrows(Axes& axes, uint32_t slot, float fw, float fh);

    // Screen-space region a figure's background covers: the bounding box of its
    // axes layout cells (plot area + colorbar and outside-legend strips) grown
    // by the figure margins, clamped to the figure size
    // (the whole figure when it has no axes).
    static Rect figure_background_region(const Figure& figure);

    // Render queued text (call after render_figure_content, before end_render_pass)
    void render_text(float screen_width, float screen_height);

    // Legends are drawn by the renderer (quads + TextRenderer) unless an
    // interactive legend overlay (the ImGui LegendInteraction) draws them on
    // top of this frame.  Runtimes that build the ImGui overlay set this to
    // true for the frames they render with it; headless export, canvas-only
    // embeds and other overlay-less paths leave it false.  Colorbars are always
    // drawn by the renderer (there is no overlay version).
    void set_legend_overlay_active(bool active) { legend_overlay_active_ = active; }

    // Offscreen exports with ExportOptions::transparent: begin_render_pass()
    // clears to transparent black and the figure background is not drawn, so
    // the framebuffer holds premultiplied colour (see unpremultiply_rgba()).
    void set_transparent_background(bool transparent) { transparent_background_ = transparent; }
    bool transparent_background() const { return transparent_background_; }

    // How much larger than at 100 % the plot's lines, dashes and markers are drawn:
    // the scale of a window's display where a window unit is a pixel (X11, Windows).
    // Where it is not (Wayland, macOS), Backend::pixel_scale() does it.  Set before
    // begin_render_pass(); images (render_figure()) are always drawn at 1.
    void  set_stroke_scale(float scale) { stroke_scale_ = scale > 0.0f ? scale : 1.0f; }
    float stroke_scale() const { return stroke_scale_; }

    bool legend_overlay_active() const { return legend_overlay_active_; }

    // Pointer position (figure pixels) for hover feedback of the renderer-drawn
    // legend: hovering a "+N more" cell shows a tooltip naming the entries it
    // summarises.  Interactive overlay-less windows set it each frame; headless
    // export never does (and render_figure() ignores it), so images keep the
    // plain "+N more" cell.
    void set_pointer(float x, float y)
    {
        pointer_valid_ = true;
        pointer_x_     = x;
        pointer_y_     = y;
    }
    void clear_pointer() { pointer_valid_ = false; }

    // "+N more" cells of the legends drawn in the last render_annotations()
    // pass (for hit-testing and tests).
    struct LegendOverflowCell
    {
        const AxesBase*          axes = nullptr;
        Rect                     cell;     // figure pixels
        std::vector<std::string> hidden;   // tooltip lines (see overflow_tooltip_lines)
        // Colour keys of the leading hidden lines that name an entry (the
        // trailing "... and K more" line, if any, has none).
        std::vector<Color> colors;
        bool               hovered = false;
    };
    const std::vector<LegendOverflowCell>& legend_overflow_cells() const
    {
        return legend_overflow_cells_;
    }

    // Set the currently selected series for highlight rendering.
    // The renderer draws a thin accent-colored line on top of selected series
    // using the same GPU pipeline — no ImGui overlay needed.
    void set_selected_series(const std::vector<const Series*>& selected);
    void clear_selected_series();

    // Series drawn faded (alpha × DIMMED_SERIES_ALPHA) under the others, so another
    // one stands out, e.g. while its legend entry is hovered.  More than
    // DIMMED_SERIES_FEW are fainter, as they add up.  Empty: none.  Interactive
    // only; exports do not set it.
    void                   set_dimmed_series(std::vector<const Series*> dimmed);
    static constexpr float DIMMED_SERIES_ALPHA     = 0.2f;
    static constexpr float DIMMED_SERIES_MIN_ALPHA = 0.05f;
    static constexpr float DIMMED_SERIES_FEW       = 10.0f;

    // Set the series type registry for custom plugin series types.
    // The Renderer subscribes to the registry's unregister notifications so a
    // plugin's per-series GPU state is released (via its cleanup_fn) before the
    // type is removed, i.e. while the plugin library is still loaded.  When
    // detaching from a registry (reg differs from the current one), the state
    // of every custom series of the old registry is released first.
    void set_series_type_registry(SeriesTypeRegistry* reg);

    // Release the plugin-owned GPU state of every custom series (live or
    // pending deferred deletion) of the given type by calling its cleanup_fn
    // now.  The plugin frees its buffers through Backend::destroy_*, which
    // defers the actual GPU destruction until in-flight frames are done;
    // host-owned buffers go through the deletion ring.  Live series are
    // re-uploaded if a type of the same name is registered again.
    // Called automatically by SeriesTypeRegistry::unregister_type().
    // Render thread only.
    void release_custom_type_state(std::string_view type_name);

    // Series kinds the backend could not draw (or drew degraded) during the
    // most recent render_figure_content() call, e.g. 3D series on the
    // experimental WebGPU backend, which has no pipeline for them.  Entries are
    // static strings, in first-seen order.  Always empty on Vulkan.
    const std::vector<std::string_view>& unsupported_series() const { return unsupported_series_; }

    // Text of the in-canvas notice listing the given kinds ("" when empty).
    static std::string format_unsupported_notice(std::span<const std::string_view> kinds);

   private:
    // Returns true if `pipeline` is valid.  Otherwise records `kind` as
    // unsupported for this figure (one log warning per kind) so the caller can
    // skip the draw and render_figure_content() can show a notice.
    bool require_pipeline(PipelineHandle pipeline, std::string_view kind);
    void note_unsupported(std::string_view kind);
    // Queue the in-canvas notice text for unsupported_series_ (if any).
    void render_unsupported_notice(Figure& figure);

    void release_custom_type_state(SeriesTypeEntry& entry);
    void release_all_custom_state();

    // Paint FigureStyle::background over the figure region when the figure
    // overrides the theme canvas colour (the render-pass clear always uses the theme).
    void render_figure_background(Figure& figure);
    // `scissor` (optional) replaces the viewport as the area that is drawn on.
    void render_axes(AxesBase&   axes,
                     const Rect& viewport,
                     uint32_t    fig_width,
                     uint32_t    fig_height,
                     const Rect* scissor = nullptr);
    // Grid planes, box, tick marks and arrows of a 3D axes.  `ubo` is the frame
    // UBO of its series, bound again at the end.
    // `cell`: where the axes may draw (axes3d_cell_rect()).
    void render_axes3d_frame(Axes3D&           axes,
                             const Axes3DView& view,
                             const Rect&       cell,
                             const FrameUBO&   ubo);

    // Visible x-range for 2D culling (nullopt = draw all)
    struct VisibleRange
    {
        double x_min;
        double x_max;
    };
    // View of the axes whose series are being uploaded / drawn (2D only):
    // limits in data space and the plot width in framebuffer pixel columns.
    // Drives M4 decimation and the density-mode opacity of dense lines.
    struct LineView
    {
        bool     valid   = false;
        double   x_min   = 0.0;
        double   x_max   = 0.0;
        uint32_t columns = 0;
        // Plot area rows and y limits (data space) and the axis scales, for
        // the density raster (density_valid when they describe a real area).
        bool      density_valid = false;
        double    y_min         = 0.0;
        double    y_max         = 0.0;
        uint32_t  rows          = 0;
        ScaleType xscale        = ScaleType::Linear;
        ScaleType yscale        = ScaleType::Linear;
    };
    LineView              line_view_;
    data::LineDensityGrid density_grid_;   // scratch for draw_density_line
    std::vector<uint8_t>  density_rgba_;   // scratch for draw_density_line

    // True when `line` would be M4-decimated for `view` (Auto mode, sorted x,
    // no markers, far more visible points than pixel columns).
    static bool line_wants_m4(const LineSeries& line, const LineView& view);
    // True when only the points near `view` are uploaded: a long line that is
    // decimated in wider views.  All of its points would be one slow frame at the
    // zoom where decimation ends.
    static bool line_wants_window(const LineSeries& line, const LineView& view);

    void render_series(Series&             series,
                       const Rect&         viewport,
                       const VisibleRange* visible = nullptr,
                       double              view_cx = 0.0,
                       double              view_cy = 0.0);
    void render_selection_highlight(AxesBase& axes, const Rect& viewport);
    // Accent halo of one selected series.  2D: drawn under the series (a wide
    // translucent line, dots only for few points); 3D: accent overlay on top.
    void render_selection_halo(AxesBase& axes, const Series& series);
    bool is_series_selected(const Series* series) const;

    // Build orthographic projection matrix for given axis limits
    void build_ortho_projection(double left, double right, double bottom, double top, float* m);
    // Build orthographic projection with proper near/far depth (for 3D ortho views)
    void build_ortho_projection_3d(float  left,
                                   float  right,
                                   float  bottom,
                                   float  top,
                                   float  near_clip,
                                   float  far_clip,
                                   float* m);

    void render_arrows(Axes3D& axes, const Axes3DView& view, const Rect& cell, const FrameUBO& ubo);
    // Fills the depth cue fields of a 3D axes' frame UBO (its view must be set).
    void set_depth_cue(FrameUBO& ubo, const Axes3D& axes);

    // Screen-space plot annotations (render_annotations.cpp): per-axes legend
    // and colorbar, drawn after the series and plot geometry so they sit on top.
    void render_annotations(Figure& figure);
    void build_legend(AxesBase& axes, const LegendConfig& config);
    void build_overflow_tooltip(const LegendOverflowCell& cell,
                                const Rect&               legend_box,
                                FontSize                  font,
                                float                     font_scale,
                                float                     row_h);
    void build_colorbar(AxesBase& axes);

    // Upload a screen-space (pixel, Y-down) orthographic projection into the
    // frame UBO and bind it.
    void bind_screen_space_ubo(float fig_width, float fig_height);

    Backend& backend_;
    // Where render_2d.cpp's draw calls go: the Backend, or series_cmds_ while
    // render_axes() records an axes' 2D series (built first, issued after).
    GpuCommandSink* cmd_sink_ = nullptr;
    GpuCommandSink& cmd() { return cmd_sink_ ? *cmd_sink_ : backend_; }
    GpuCommandList  series_cmds_;
    // While render_axes() draws the series of 2D axes: where their values are and
    // what they are cut off at.  For series with limits.
    std::optional<DataMap2D> limits_map_;
    PixelRect                series_clip_;
    const ui::PlotTheme&     theme_;
    TextRenderer             text_renderer_;
    SeriesTypeRegistry*      series_type_registry_    = nullptr;
    uint64_t                 series_type_listener_id_ = 0;

    // Labels ellipsized during the current frame (see truncated_text_regions()).
    std::vector<TruncatedTextRegion> truncated_text_regions_;
    std::vector<PlotLabelRegion>     plot_label_regions_;

    // The current view's looks of the series (set by render_figure_content),
    // null: every series as it is.
    const SeriesLooks* looks_ = nullptr;
    SeriesLook         look_of(const Series& series) const;
    float              frame_opacity(const AxesBase& axes) const;   // SeriesLooks

    // Colours of the figure's plot surface for the current render_figure_content()
    // call (PlotTheme::plot_surface_colors()); null outside of it.
    const ui::ThemeColors* plot_colors_ = nullptr;
    const ui::ThemeColors& plot_colors() const;

    // Colour vision deficiency preview of the current render_figure_content()
    // call (PlotTheme::cvd_preview(); None for exports).  plot_colors()
    // already carries it; series / legend colours go through series_view_color().
    ui::CVDType cvd_preview_{};   // value 0: CVDType::None
    Color       series_view_color(const Color& c) const;

    // See unsupported_series().  unsupported_warned_ persists across frames so
    // each kind is logged only once.
    std::vector<std::string_view> unsupported_series_;
    std::vector<std::string_view> unsupported_warned_;

    PipelineHandle line_pipeline_;
    PipelineHandle scatter_pipeline_;
    PipelineHandle scatter_colormap_pipeline_;
    PipelineHandle grid_pipeline_;
    PipelineHandle overlay_pipeline_;   // Triangle-list topology for filled shapes (2D arrowheads)
    PipelineHandle stat_fill_pipeline_;   // Triangle-list, vec2+alpha, per-vertex gradient fills
    PipelineHandle image2d_pipeline_;     // 2D image quad (ImageSeries), values + LUT textures
    PipelineHandle arrow3d_pipeline_;     // Triangle-list, vec3, depth test ON (3D arrowheads)

    // 3D pipelines
    PipelineHandle line3d_pipeline_;
    PipelineHandle scatter3d_pipeline_;
    PipelineHandle mesh3d_pipeline_;
    PipelineHandle surface3d_pipeline_;
    PipelineHandle grid3d_pipeline_;
    PipelineHandle grid_overlay3d_pipeline_;

    // Wireframe 3D pipelines (line topology)
    PipelineHandle surface_wireframe3d_pipeline_;
    PipelineHandle surface_wireframe3d_transparent_pipeline_;

    // Transparent 3D pipelines (depth test ON, depth write OFF)
    PipelineHandle line3d_transparent_pipeline_;
    PipelineHandle scatter3d_transparent_pipeline_;
    PipelineHandle mesh3d_transparent_pipeline_;
    PipelineHandle surface3d_transparent_pipeline_;

    BufferHandle frame_ubo_buffer_;
    // Per-axes GPU buffers for grid and border vertices.
    // One per frame in flight, so each frame reads from its own GPU buffer
    // instead of sharing it with the next frame's upload.
    static constexpr uint32_t FRAME_BUFFER_SLOTS = MAX_FRAMES_IN_FLIGHT;

    // A single shared buffer is unsafe because all subplot draws are recorded
    // into one command buffer — the host-visible upload for subplot N overwrites
    // the data that subplot N-1's draw command still references.
    struct AxesGpuData
    {
        // Per-slot to avoid CPU/GPU hazard: with MAX_FRAMES_IN_FLIGHT=2, frame N
        // reads slot[0] while frame N+1 writes slot[1], and vice-versa.
        BufferHandle grid_buffer[FRAME_BUFFER_SLOTS];
        size_t       grid_capacity[FRAME_BUFFER_SLOTS] = {};
        BufferHandle minor_grid_buffer[FRAME_BUFFER_SLOTS];
        size_t       minor_grid_capacity[FRAME_BUFFER_SLOTS] = {};
        // 2D text-annotation arrows (screen-space triangles, per-slot)
        BufferHandle annotation_buffer[FRAME_BUFFER_SLOTS];
        size_t       annotation_capacity[FRAME_BUFFER_SLOTS] = {};
        // Bands of the marked ranges (as the arrows)
        BufferHandle marked_buffer[FRAME_BUFFER_SLOTS];
        size_t       marked_capacity[FRAME_BUFFER_SLOTS] = {};
        // Bands of state series (screen-space triangles, per-slot)
        BufferHandle state_buffer[FRAME_BUFFER_SLOTS];
        size_t       state_capacity[FRAME_BUFFER_SLOTS] = {};
        // Lines of a 3D axes (vec3 vertices).  Each slot keeps its own until what
        // they are made from changes.
        struct Lines3D
        {
            struct Key
            {
                double               lo[3], hi[3];   // axes limits
                axes3d_box::BoxFaces faces;
                int                  selection                    = 0;   // grid planes / box style
                bool                 operator==(const Key&) const = default;
            };
            BufferHandle       buffer[FRAME_BUFFER_SLOTS];
            size_t             capacity[FRAME_BUFFER_SLOTS]     = {};
            uint32_t           vertex_count[FRAME_BUFFER_SLOTS] = {};
            std::optional<Key> key[FRAME_BUFFER_SLOTS];
        };
        Lines3D grid3d;
        Lines3D box3d;
        Lines3D ticks3d;
        // 3D arrows
        BufferHandle arrow_tri_buffer[FRAME_BUFFER_SLOTS];
        size_t       arrow_tri_capacity[FRAME_BUFFER_SLOTS] = {};

        // Camera-relative rendering: current view center for 2D axes.
        // Grid and border vertices are generated relative to this origin.
        double view_center_x = 0.0;
        double view_center_y = 0.0;
        // Cached per-frame axis limits — read once at the top of render_axes
        // and reused by all sub-functions to prevent mid-frame inconsistency
        // (e.g. when a ROS subscriber appends data on another thread).
        double cached_xlim_min = 0.0;
        double cached_xlim_max = 1.0;
        double cached_ylim_min = 0.0;
        double cached_ylim_max = 1.0;
        // Scale types and axis-space half ranges used for this frame's
        // projection (equal to the data half ranges on linear axes).
        ScaleType xscale            = ScaleType::Linear;
        ScaleType yscale            = ScaleType::Linear;
        double    axis_half_range_x = 0.5;
        double    axis_half_range_y = 0.5;
    };
    std::unordered_map<const AxesBase*, AxesGpuData> axes_gpu_data_;
    // Destroyed callback installed on every drawn axes.  It holds only a weak
    // reference, so an axes that outlives the renderer calls nothing.
    struct AxesDestroyedHook
    {
        std::weak_ptr<Renderer*> renderer;
        void                     operator()(const AxesBase* axes) const
        {
            if (auto r = renderer.lock())
                (*r)->notify_axes_destroyed(axes);
        }
    };
    std::shared_ptr<Renderer*> self_token_ = std::make_shared<Renderer*>(this);
    void                       watch_axes(AxesBase& axes);

    // Cached series type — avoids 6x dynamic_cast per series per frame.
    enum class SeriesType : uint8_t
    {
        Unknown = 0,
        Module,     // drawn by its series module (SeriesGpuData::module)
        Module3D,   // drawn by its 3D series module (SeriesGpuData::module3d)
        Custom,     // Plugin-defined custom series type
    };

    // Per-series GPU buffers (keyed by series pointer address)
    struct SeriesGpuData
    {
        BufferHandle ssbo;
        size_t       uploaded_count = 0;
        size_t       ssbo_capacity =
            0;   // Allocated element capacity (>= uploaded_count); floats for Mesh/Shape3D
        size_t ssbo_stride_floats = 0;
        // The ssbo holds a stream of points: the first one drawn is at
        // first_slot, points dropped by the series lie before it.  With the same
        // edition and offsets, only samples from stream_end on are new.
        uint32_t       first_slot = 0;
        StreamPosition stream;            // of slot 0; edition 0: not a stream
        uint64_t       stream_end  = 0;   // stream index after the last point uploaded
        double         stream_xoff = 0.0;
        double         stream_yoff = 0.0;
        BufferHandle   index_buffer;
        size_t         index_count = 0;
        BufferHandle   fill_buffer;   // Vertex buffer for filled triangles
        size_t         fill_vertex_count    = 0;
        size_t         fill_vertex_capacity = 0;   // Allocated vertex capacity
        BufferHandle   outlier_buffer;             // SSBO for box plot outlier points
        // 3D series: line-list indices into ssbo (Series3DGeometry::edges) and
        // the vertices of lines on the floor of the box.
        BufferHandle aux_index_buffer;
        size_t       aux_index_count = 0;
        BufferHandle aux_vertex_buffer;
        size_t       aux_vertex_count = 0;
        // Allocated bytes of the 3D series' buffers.
        size_t     index_capacity      = 0;
        size_t     aux_index_capacity  = 0;
        size_t     aux_vertex_capacity = 0;
        size_t     outlier_count       = 0;
        size_t     outlier_capacity    = 0;   // Allocated outlier capacity
        SeriesType type                = SeriesType::Unknown;
        // What draws the series when type is Module.
        const SeriesModule*   module   = nullptr;
        const Series3DModule* module3d = nullptr;   // ... Module3D
        // Camera-relative rendering: double-precision origin subtracted
        // from data during upload.  Eliminates catastrophic cancellation
        // at deep zoom by keeping GPU floats small.
        double origin_x = 0.0;
        double origin_y = 0.0;
        // Scale types the data was mapped through at upload; a change of axis
        // scale forces a re-upload.
        ScaleType upload_xscale = ScaleType::Linear;
        ScaleType upload_yscale = ScaleType::Linear;
        // Series::change_generation() of the last upload (0: never).  The
        // series' dirty flag is cleared by the first renderer that uploads it;
        // the others see by this that they have not.
        uint64_t uploaded_generation = 0;
        // Upload skip optimisation (WS-5.2)
        uint64_t data_generation = 0;   // Monotonic counter; incremented when data changes
        // 3D series: centroid (data space) for the back-to-front order, and the
        // Series::change_generation() it was computed from (0: never).
        vec3     centroid{0.0f, 0.0f, 0.0f};
        uint64_t centroid_generation = 0;
        // ... of each of a ShapeSeries3D's shape_ranges().
        std::vector<vec3> shape_centroids;
        // Positions of a 3D series were uploaded relative to this.
        vec3 origin3d;
        // ImageSeries: value (or RGBA) texture and colormap lookup table.
        // Replaced via destroy_texture (deferred by the backend) and freed by
        // destroy_series_buffers on the render thread.
        TextureHandle image_texture;
        TextureHandle lut_texture;
        uint64_t      lut_generation = 0;
        // Scatter / surface: the colormap lut_texture was built from.
        Colormap lut_colormap;
        // Colour vision deficiency preview lut_texture was simulated for.
        ui::CVDType lut_cvd{};
        // Plugin custom series type fields
        std::string custom_type_name;   // Links to SeriesTypeRegistry entry
        // Opaque per-series state owned by the plugin.  The plugin allocates it
        // in upload_fn (which receives this slot by reference) and frees it in
        // cleanup_fn when the series' GPU data is destroyed.
        void* plugin_gpu_state = nullptr;
        // Set when plugin_gpu_state was released because the type was
        // unregistered: forces a re-upload so a type registered again under
        // the same name rebuilds its state from scratch.
        bool plugin_state_released = false;

        // ShapeSeries3D: indices() with each translucent shape's triangles
        // (SurfaceSeries / MeshSeries: all triangles) sorted back to front for
        // the camera in sort_key (see prepare_shape3d_sorted_indices and
        // prepare_mesh_sorted_indices).  Uploaded per frame slot so the
        // in-flight frame's copy is never overwritten.
        uint64_t              geometry_serial = 0;
        TriangleSorter        sorter;
        uint64_t              sorter_geometry = 0;   // geometry_serial it was given
        std::vector<uint32_t> sort_triangles;        // what it sorts, if nobody else keeps them
        std::vector<uint32_t> sorted_indices;
        std::vector<double>   sort_key;
        std::vector<double>   sort_view;      // key of the last frame, sorted or not
        vec3                  sort_forward;   // where the camera looked for sort_key
        uint64_t              sorted_version = 0;
        BufferHandle          sorted_index_buffer[FRAME_BUFFER_SLOTS];
        size_t                sorted_index_capacity[FRAME_BUFFER_SLOTS] = {};
        uint64_t              sorted_slot_version[FRAME_BUFFER_SLOTS]   = {};
        // Slot whose sorted buffer is current, and the render pass
        // (render_pass_serial_) it was prepared for; used only within it.
        int      sorted_ready_slot   = -1;
        uint64_t sorted_ready_serial = 0;

        // Line2D drawn from derived geometry (step corners and/or M4
        // decimation): the ssbo holds line_vertex_count line vertices, then
        // (steps with markers) the data points for the markers at marker_base.
        bool line_transformed = false;
        bool line_decimated   = false;
        // Lowest and highest values, for decimating again when the view moves.
        data::M4Blocks line_blocks;
        // The line vertices are the data points from line_window_first on.
        bool      line_window       = false;
        uint32_t  line_window_first = 0;
        DrawStyle line_draw_style   = DrawStyle::Default;
        uint32_t  line_vertex_count = 0;
        uint32_t  marker_base       = 0;
        uint32_t  marker_count      = 0;
        // The points uploaded are those of one view (SeriesGeometry::of_view),
        // which had these x limits.
        bool   view_points = false;
        double view_x_min  = 0.0;
        double view_x_max  = 0.0;
        // View the decimated geometry was built for (re-decimate when it changes).
        double   decim_x_min   = 0.0;
        double   decim_x_max   = 0.0;
        uint32_t decim_columns = 0;
        // Dashed 2D lines: CPU copy of the uploaded vec2 points and, per frame
        // slot, an (x, y, dash phase) buffer for the line pipeline, rebuilt
        // when the data, the zoom or the dash period changes.
        std::vector<float> line_points;
        uint64_t           line_points_serial = 0;
        struct DashPhaseKey
        {
            uint64_t serial                                = 0;
            double   px_x                                  = 0.0;
            double   px_y                                  = 0.0;
            double   period                                = 0.0;
            double   start                                 = 0.0;
            bool     operator==(const DashPhaseKey&) const = default;
        };
        // Dash phase at the first point, for the scale it was last drawn with.
        double       dash_start = 0.0;
        LineScale    dash_scale;
        BufferHandle dash_phase_buffer[FRAME_BUFFER_SLOTS];
        size_t       dash_phase_capacity[FRAME_BUFFER_SLOTS] = {};
        DashPhaseKey dash_phase_key[FRAME_BUFFER_SLOTS];
        // The same for a dashed 3D line: (x, y, z, dash phase).
        struct DashPhaseKey3D
        {
            uint64_t serial = 0;
            mat4     clip;
            float    width                                   = 0.0f;
            float    height                                  = 0.0f;
            double   period                                  = 0.0;
            bool     operator==(const DashPhaseKey3D&) const = default;
        };
        DashPhaseKey3D dash_phase_key_3d[FRAME_BUFFER_SLOTS];
        // DenseLineMode::Density: coverage raster of the visible line drawn as
        // one RGBA texture (see draw_density_line), rebuilt when the key changes.
        struct DensityKey
        {
            uint64_t  generation = 0;
            double    x_min = 0.0, x_max = 0.0, y_min = 0.0, y_max = 0.0;
            uint32_t  cols = 0, rows = 0;
            uint32_t  first_pt = 0, pt_count = 0;
            float     color[4]                            = {};
            float     half_width                          = 0.0f;
            ScaleType xscale                              = ScaleType::Linear;
            ScaleType yscale                              = ScaleType::Linear;
            bool      operator==(const DensityKey&) const = default;
        };
        TextureHandle density_texture;
        DensityKey    density_key;
    };
    std::unordered_map<const Series*, SeriesGpuData> series_gpu_data_;

    // Line upload with step corners and/or M4 decimation.  Returns false
    // (and uploads nothing) when the line is drawn from its plain points.
    bool upload_line_geometry(LineSeries&    line,
                              SeriesGpuData& gpu,
                              double         origin_x,
                              double         origin_y,
                              ScaleType      xscale,
                              ScaleType      yscale);
    // Segment range of a line's ssbo to draw for the visible data points.
    // The points of a line that `view` shows, with one more on each side.
    static LineDrawRange line_points_in_view(const LineSeries& line, const LineView& view);
    static bool          line_window_covers(const LineSeries&    line,
                                            const SeriesGpuData& gpu,
                                            const LineView&      view);
    static LineDrawRange line_segments_to_draw(const SeriesGpuData& gpu,
                                               const LineDrawRange& range);

    // Series modules (draw/series_module.hpp): what a series draws is listed in
    // series_draws_, then drawn from its GPU buffers (render_2d.cpp).
    SeriesView series_view(const Series& series, const Color& color, float opacity) const;
    // Colour a series is drawn in: per-view overrides, theme, dimming; its alpha
    // holds the opacity, which is also returned alone.
    Color drawn_color(const Series& series, float& opacity) const;
    // A 3D series, or part of one (render_3d.cpp).
    struct Series3DPart
    {
        // Opaque lines and markers have soft edges, which blend with what is
        // behind them: their cores draw with the opaque series, their edges
        // after all of those.  The values are those of line3d.frag.
        enum class Pass : uint8_t
        {
            All,
            Core,
            Edge,
        };

        int      part        = -1;      // see SeriesView
        bool     opaque_only = false;   // leave out what blends
        uint32_t first       = 0;       // of the part's indices, when count > 0
        uint32_t count       = 0;
        Pass     pass        = Pass::All;
    };
    void render_series3d(Series&             series,
                         SeriesGpuData&      gpu,
                         const Series3DPart& part,
                         const Axes3DView&   view);
    // `overlay`: an accent over the series, drawn like opaque ones.  `dash_phases`
    // holds the points of a dashed line; without them it is solid.
    void draw_series3d_primitives(SeriesGpuData&             gpu,
                                  const SeriesPushConstants& base,
                                  bool                       overlay,
                                  Series3DPart::Pass         pass        = Series3DPart::Pass::All,
                                  BufferHandle               dash_phases = {});

    void                           upload_series3d(Series& series, SeriesGpuData& gpu);
    bool                           draw_series_primitives(const Series&                    series,
                                                          SeriesGpuData&                   gpu,
                                                          const SeriesPushConstants&       base,
                                                          std::span<const SeriesPrimitive> primitives,
                                                          const VisibleRange*              visible,
                                                          double                           view_cx,
                                                          double                           view_cy);
    void                           draw_series_markers(SeriesGpuData&         gpu,
                                                       SeriesPushConstants    pc,
                                                       const SeriesPrimitive& p,
                                                       BufferHandle           points,
                                                       uint32_t               first,
                                                       uint32_t               count);
    void                           draw_series_image(const ImageSeries& image,
                                                     SeriesGpuData&     gpu,
                                                     float              opacity,
                                                     double             view_cx,
                                                     double             view_cy);
    SeriesDraws                    series_draws_;
    std::vector<Series3DPrimitive> series3d_draws_;
    // Incremented by begin_render_pass(); tags per-pass state such as
    // SeriesGpuData::sorted_ready_serial.
    uint64_t render_pass_serial_ = 0;
    // Axes3DView::origin of the 3D axes being drawn.
    vec3 origin3d_;
    // Data z (from that origin) of the 3D box floor (back z pane) the current axes'
    // surface contour projections are drawn on; set per 3D axes before its series.
    float contour_floor_z_ = 0.0f;

    // Sorts the triangles of @p series' translucent ranges back to front for
    // @p cam (re-sorting only when the camera, model matrix, geometry or
    // transparency changed) and uploads them into this frame slot's sorted
    // index buffer; sets gpu.sorted_ready_slot.  Render thread only.
    // Same for a translucent solid SurfaceSeries / MeshSeries: all of its
    // triangles (6-float position+normal vertices) as one sorted block.  With
    // more triangles than this a sort takes a good part of a frame: while the
    // camera moves in a window, it is then only done again after a turn.
    static constexpr size_t kMeshTrianglesSortedEveryFrame = 262144;
    void                    prepare_mesh_sorted_indices(SeriesGpuData& gpu,
                                                        const Series&  series,
                                                        const mat4&    model,
                                                        const Camera&  cam);
    // Cache key of a camera/geometry-dependent triangle sort.
    static std::vector<double> triangle_sort_key(const SeriesGpuData& gpu,
                                                 const mat4&          model,
                                                 const Camera&        cam,
                                                 size_t               index_count);
    static TriangleSortView    triangle_sort_view(const mat4& model, const Camera& cam);
    // Gives gpu.sorter the geometry that was uploaded, unless it has it.
    static void set_sorter_geometry(SeriesGpuData&            gpu,
                                    std::span<const uint32_t> indices,
                                    std::span<const float>    vertices);
    // This pass's back-to-front sorted index buffer when @p transparent and one
    // was prepared, otherwise the series' generation-order index buffer.
    BufferHandle sorted_index_buffer_or(const SeriesGpuData& gpu, bool transparent) const
    {
        const int slot = gpu.sorted_ready_slot;
        if (transparent && slot >= 0 && gpu.sorted_ready_serial == render_pass_serial_
            && gpu.sorted_index_buffer[slot])
            return gpu.sorted_index_buffer[slot];
        return gpu.index_buffer;
    }
    // Uploads gpu.sorted_indices into this frame slot's sorted index buffer
    // (when that slot is out of date) and marks it ready for this pass.
    void upload_sorted_indices(SeriesGpuData& gpu);
    // (x, y, dash phase) buffer for a dashed 2D line drawn this frame, or a
    // null handle when the series has no CPU point copy (see line_points).
    BufferHandle prepare_dash_phase_buffer(SeriesGpuData& gpu, const SeriesPushConstants& pc);
    BufferHandle prepare_dash_phase_buffer_3d(const Series&     series,
                                              SeriesGpuData&    gpu,
                                              const Axes3DView& view,
                                              double            period);
    bool         upload_dash_phases(SeriesGpuData& gpu, uint32_t slot);
    // The parts of a series with limits, each cut off at its band of values.
    // True when a line was drawn as its density texture.
    bool draw_limit_bands(const Series&              series,
                          SeriesGpuData&             gpu,
                          const SeriesPushConstants& base,
                          const VisibleRange*        visible,
                          double                     view_cx,
                          double                     view_cy);
    // Draw segments [first_seg, first_seg + seg_count) of the series' point
    // buffer with the line pipeline as one joined polyline (a dashed one with
    // a continuous dash phase).
    void draw_polyline(SeriesPushConstants pc,
                       SeriesGpuData&      gpu,
                       uint32_t            first_seg,
                       uint32_t            seg_count);
    // DenseLineMode::Density: draw the visible points [first_pt, first_pt +
    // pt_count) as one texture of per-pixel coverage with alpha
    // 1 - (1 - pc.color.a)^coverage.  False (nothing drawn) when the view or
    // the image pipeline is unavailable; the caller then draws the polyline.
    bool draw_density_line(const Series&              line,
                           SeriesGpuData&             gpu,
                           const SeriesPushConstants& pc,
                           uint32_t                   first_pt,
                           uint32_t                   pt_count,
                           double                     view_cx,
                           double                     view_cy);
    // Keep (or drop) the CPU copy of a 2D line's uploaded points that dashed
    // lines need for their phase buffer.
    void store_line_points(SeriesGpuData& gpu, const Series& series, const float* xy, size_t n);
    void prepare_shape3d_sorted_indices(SeriesGpuData&                     gpu,
                                        const ShapeSeries3D&               series,
                                        const mat4&                        model,
                                        const Camera&                      cam,
                                        std::span<const Series3DPrimitive> ranges);

    // (Re)create the value texture / colormap LUT of an image whose grid or
    // colormap changed since the last upload.  Render thread only.
    void upload_image_textures(const ImageSeries& image, SeriesGpuData& gpu);
    // Colormap lookup table (Colormap::rgba8, LUT_SIZE x 1) of a scatter or
    // surface series, rebuilt when the colormap changes; read by
    // scatter_colormap.frag and surface3d.frag as set 2.  Invalid on failure.
    TextureHandle colormap_lut(SeriesGpuData& gpu, const Colormap& cm);
    // An RGBA8 lookup table through the active CVD preview (cvd_preview_).
    template <typename Lut>
    void simulate_lut(Lut& rgba8) const;

    // Destroy all GPU buffer handles held by a SeriesGpuData or AxesGpuData.
    void destroy_series_buffers(SeriesGpuData& gpu);
    void destroy_axes_buffers(AxesGpuData& gpu);

    // Currently selected series for GPU-rendered highlight.
    std::vector<const Series*> selected_series_;
    // Series faded behind an emphasised one (legend hover).
    std::vector<const Series*> dimmed_series_;
    bool                       is_dimmed(const Series& series) const;

    // Reusable scratch buffer for interleaving series data before GPU upload.
    // Avoids per-frame heap allocations for animated/streaming series.
    std::vector<float> upload_scratch_;
    uint32_t           upload_scratch_idle_ = 0;   // frames since much of it was used
    // At least `floats` of it.
    float* upload_scratch(size_t floats);
    // Gives large scratch memory back that no frame has needed for a while.
    void release_idle_scratch();
    // Line geometry scratch (M4 indices, gathered points, step vertices).
    std::vector<uint32_t> line_keep_scratch_;
    std::vector<double>   line_x_scratch_;
    std::vector<double>   line_y_scratch_;
    std::vector<double>   step_x_scratch_;
    std::vector<double>   step_y_scratch_;
    std::vector<float>    dash_phase_scratch_;
    // Logical px per axis-space unit of the 2D axes being drawn (set with its
    // projection in render_axes); used for dash phases.
    double line_px_per_unit_x_ = 1.0;
    double line_px_per_unit_y_ = 1.0;

    // Reusable scratch buffers for per-frame vertex generation.
    // Avoids heap allocations in render_grid_2d and render_axes3d_frame.
    std::vector<float> grid_scratch_;
    std::vector<float> arrow_tri_scratch_;

    // Per-figure GPU buffers for screen-space overlay (border + tick marks).
    // A single shared buffer is unsafe in split view: all figures render inside
    // ONE command buffer, so figure N's upload overwrites the data that figure
    // N-1's draw command still references.
    struct FigureGpuData
    {
        // Per-slot to avoid CPU/GPU hazard during continuous zoom/resize.
        BufferHandle overlay_line_buffer[FRAME_BUFFER_SLOTS];
        size_t       overlay_line_capacity[FRAME_BUFFER_SLOTS] = {};
        // Legend / colorbar geometry: vec2 vertices (triangles + line lists)
        // and vec2 SSBO points (line and marker swatches).
        BufferHandle annotation_vertex_buffer[FRAME_BUFFER_SLOTS];
        size_t       annotation_vertex_capacity[FRAME_BUFFER_SLOTS] = {};
        BufferHandle annotation_point_buffer[FRAME_BUFFER_SLOTS];
        size_t       annotation_point_capacity[FRAME_BUFFER_SLOTS] = {};
        // Two triangles covering the figure background (override colour only).
        BufferHandle background_buffer[FRAME_BUFFER_SLOTS];
    };
    void                                             destroy_figure_buffers(FigureGpuData& gpu);
    std::unordered_map<const Figure*, FigureGpuData> figure_gpu_data_;

    // Reusable scratch buffer for screen-space overlay vertex generation.
    std::vector<float> overlay_line_scratch_;
    std::vector<float> annotation_tri_scratch_;
    // Per-annotation {first_vertex, vertex_count, rgba} for the arrow draws of one axes.
    struct AnnotationArrowDraw
    {
        uint32_t first;
        uint32_t count;
        float    color[4];
        size_t   text_before;   // texts it covers: TextRenderer::queued() at its own text
        bool     clipped;       // TextAnnotation::clip()
    };
    std::vector<AnnotationArrowDraw> annotation_arrow_draws_;
    // TextRenderer::queued() before the text of each annotation (render_plot_text()).
    std::unordered_map<const TextAnnotation*, size_t> annotation_text_start_;

    // Legend / colorbar annotation state (render_annotations.cpp).
    bool                            legend_overlay_active_  = false;
    bool                            pointer_valid_          = false;
    bool                            transparent_background_ = false;
    float                           stroke_scale_           = 1.0f;
    float                           pointer_x_              = 0.0f;
    float                           pointer_y_              = 0.0f;
    std::vector<LegendOverflowCell> legend_overflow_cells_;
    float                           annotation_fig_w_ = 0.0f;   // figure size during
    float                           annotation_fig_h_ = 0.0f;   // render_annotations()
    // One recorded draw of the annotation pass.  Vertex kinds index
    // annotation_vertex_scratch_ (in vertices); Segment / Marker index
    // annotation_point_scratch_ (in points).
    struct AnnotationDraw
    {
        enum class Kind : uint8_t
        {
            Triangles,   // overlay pipeline, triangle list
            Lines,       // grid pipeline, line list
            Segment,     // line pipeline, one segment points[first]..points[first+1]
            Marker,      // scatter pipeline, one marker at points[first]
        };
        Kind                kind  = Kind::Triangles;
        uint32_t            first = 0;
        uint32_t            count = 0;
        SeriesPushConstants pc{};
    };
    std::vector<AnnotationDraw> annotation_draws_;
    std::vector<float>          annotation_vertex_scratch_;
    std::vector<float>          annotation_point_scratch_;
    // Last corner chosen for LegendPosition::Best per axes (hysteresis, so a
    // streaming plot's legend does not jump between corners every frame).
    std::unordered_map<const AxesBase*, LegendPosition> legend_best_corner_;

    // Double-buffered deferred deletion: resources removed in frame N are
    // destroyed in frame N+2 (after MAX_FRAMES_IN_FLIGHT fence waits).
    static constexpr uint32_t DELETION_RING_SIZE = MAX_FRAMES_IN_FLIGHT + 2;
    std::array<std::vector<SeriesGpuData>, DELETION_RING_SIZE> deletion_ring_;
    uint32_t                                                   deletion_ring_write_ = 0;
    // Custom-series pipelines retired by SeriesTypeRegistry::unregister_type,
    // destroyed with the same frame delay as deletion_ring_.
    std::array<std::vector<PipelineHandle>, DELETION_RING_SIZE> pipeline_deletion_ring_;
};

}   // namespace spectra
