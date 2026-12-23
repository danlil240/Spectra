#include <spectra/embed.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <optional>

#include "render/backend.hpp"
#include "render/pixel_scale.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include <spectra/figure_registry.hpp>
#include "core/figure_layout.hpp"
#include "ui/input/input.hpp"
#include "ui/input/plot_cursor.hpp"
#include "ui/theme/theme.hpp"
#include "embed_detail.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "core/layout.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include <imgui.h>
#endif

namespace spectra
{

// ─── EmbedSurface::Impl ────────────────────────────────────────────────────

struct EmbedSurface::Impl
{
    EmbedConfig config;

    ui::ThemeManager               theme_mgr;
    std::unique_ptr<VulkanBackend> backend;
    std::unique_ptr<Renderer>      renderer;
    FigureRegistry                 registry;
    InputHandler                   input;

    Figure*  active_fig    = nullptr;
    FigureId active_fig_id = INVALID_FIGURE_ID;

    bool initialized = false;

    // ── Background ──────────────────────────────────────────────────────
    float background_alpha() const { return std::clamp(config.background_alpha, 0.0f, 1.0f); }

    // The frame was drawn onto nothing: put the background under it, as opaque
    // as asked for, and turn premultiplied colour into straight colour.
    void finish_translucent(uint8_t* rgba, size_t pixel_count) const
    {
        const ui::Color canvas =
            ui::simulate_cvd(theme_mgr.colors().bg_canvas, theme_mgr.cvd_preview());
        Color bg(canvas.r, canvas.g, canvas.b);
        if (active_fig && active_fig->style().background_override)
            bg = active_fig->style().background;
        const float alpha = background_alpha();
        if (alpha > 0.0f)
        {
            const float under[4] = {bg.r * alpha, bg.g * alpha, bg.b * alpha, alpha};
            for (size_t i = 0; i < pixel_count; ++i)
            {
                uint8_t*    px     = rgba + i * 4;
                const float shines = 255.0f - static_cast<float>(px[3]);
                for (int c = 0; c < 4; ++c)
                    px[c] = static_cast<uint8_t>(
                        std::min(255.0f, static_cast<float>(px[c]) + under[c] * shines + 0.5f));
            }
        }
        unpremultiply_rgba(rgba, pixel_count);
    }

    // Tell the host that its picture is out of date.  Call it last: the host
    // may render inside the callback, and even call update(), which asks again
    // while something moves.  Such a request is reported once the callback has
    // returned.  A second one in a row counts only while an animation runs, which
    // comes to an end: with a frame callback, update() asks every time.
    bool in_redraw_cb = false;
    bool redraw_asked = false;
    void request_redraw()
    {
        redraw_asked = true;
        if (!initialized || in_redraw_cb)
            return;
        struct Scope
        {
            bool& flag;
            ~Scope() { flag = false; }
        } scope{in_redraw_cb};
        in_redraw_cb = true;

        constexpr int MAX_REPEATS = 1000;   // a host that updates by 0 s
        for (int repeat = 0; repeat <= MAX_REPEATS; ++repeat)
        {
            const RedrawCallback cb = redraw_cb;
            if (!cb)
                return;
            const bool moving = animating();
            redraw_asked      = false;
            cb();
            if (!redraw_asked || !initialized || (repeat > 0 && !moving))
                return;
        }
    }

    // Moving the pointer changes the picture: the UI follows it, or a drag does.
    bool pointer_draws() const
    {
#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
            return true;
#endif
        return input.is_any_drag_active() || input.has_active_gesture();
    }

    // The picture changes without input.
    bool animating() const
    {
#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui && imgui_ui->has_active_chrome_animations())
            return true;
#endif
        return input.has_active_animations();
    }

    // Callbacks
    RedrawCallback       redraw_cb;
    CursorChangeCallback cursor_cb;
    TooltipCallback      tooltip_cb;
    FrameCallback        frame_cb;
    float                frame_time = 0.0f;

    // Time the UI moves on with the next picture: what the host passed to
    // update() since the last one or, when it does not call that, the time gone by.
    float updated_time = 0.0f;
    std::optional<std::chrono::steady_clock::time_point> last_render;
    float                                                ui_step()
    {
        const auto now  = std::chrono::steady_clock::now();
        float      step = updated_time;
        if (step <= 0.0f)
            step = last_render ? std::chrono::duration<float>(now - *last_render).count()
                               : 1.0f / 60.0f;
        updated_time = 0.0f;
        last_render  = now;
        return std::clamp(step, 1.0f / 240.0f, 0.1f);
    }

    // Interactive event callbacks
    PointSelectedCallback  point_selected_cb;
    SeriesSelectedCallback series_selected_cb;
    HoverCallback          hover_cb;
    ViewChangedCallback    view_changed_cb;
    const Series*          last_hover_series = nullptr;
    std::size_t            last_hover_index  = 0;
    bool                   has_last_view     = false;
    double                 last_view[4]      = {0.0, 0.0, 0.0, 0.0};
    std::string            last_tooltip;
    float                  last_tooltip_x = 0.0f;
    float                  last_tooltip_y = 0.0f;

#ifdef SPECTRA_USE_IMGUI
    // The hover tooltip for the host: name and rows, or "" when there is none.
    void dispatch_tooltip()
    {
        if (!tooltip_cb || !data_interaction)
            return;
        const auto& np    = data_interaction->nearest_point();
        const bool  shown = np.found && data_interaction->tooltip_active() && !np.is_3d
                           && np.distance_px <= data_interaction->snap_radius();
        std::string text;
        if (shown)
        {
            text = tooltip_series_name(np);
            for (const TooltipRow& row : tooltip_rows(np))
                text += "\n" + row.label + ": " + row.value;
        }
        const float x = shown ? np.screen_x * layout_scale() : last_tooltip_x;
        const float y = shown ? np.screen_y * layout_scale() : last_tooltip_y;
        if (text == last_tooltip && x == last_tooltip_x && y == last_tooltip_y)
            return;
        last_tooltip   = text;
        last_tooltip_x = x;
        last_tooltip_y = y;
        tooltip_cb(text, x, y);
    }
#endif

    // Fire hover/view-changed callbacks based on current interaction state.
    void dispatch_interaction_events(Figure* active_fig)
    {
#ifdef SPECTRA_USE_IMGUI
        if (hover_cb && data_interaction)
        {
            const auto&   np = data_interaction->nearest_point();
            const Series* s  = np.found ? np.series : nullptr;
            if (s != last_hover_series || (s && np.point_index != last_hover_index))
            {
                last_hover_series = s;
                last_hover_index  = np.point_index;
                if (s)
                {
                    int ai = -1;
                    int si = -1;
                    embed_detail::find_series_indices(active_fig, s, ai, si);
                    hover_cb(ai, si, np.point_index, np.data_x, np.data_y);
                }
                else
                {
                    hover_cb(-1, -1, 0, 0.0, 0.0);
                }
            }
        }
#endif
        if (view_changed_cb && active_fig)
        {
            auto& axes2d = active_fig->axes_mut();
            if (!axes2d.empty() && axes2d[0])
            {
                const auto xl = axes2d[0]->x_limits();
                const auto yl = axes2d[0]->y_limits();
                if (!has_last_view || xl.min != last_view[0] || xl.max != last_view[1]
                    || yl.min != last_view[2] || yl.max != last_view[3])
                {
                    has_last_view = true;
                    last_view[0]  = xl.min;
                    last_view[1]  = xl.max;
                    last_view[2]  = yl.min;
                    last_view[3]  = yl.max;
                    view_changed_cb(xl.min, xl.max, yl.min, yl.max);
                }
            }
        }
    }

    // ── Cursor shape ────────────────────────────────────────────────────
    // The host draws the cursor: report the plot cursor for the active tool
    // through cursor_cb whenever it changes.
    CursorShape last_cursor_shape = CursorShape::Arrow;
    double      pointer_x         = 0.0;
    double      pointer_y         = 0.0;
    bool        pointer_known     = false;

    static CursorShape to_cursor_shape(PlotCursor c)
    {
        switch (c)
        {
            case PlotCursor::OpenHand:
                return CursorShape::Hand;
            case PlotCursor::Grabbing:
                return CursorShape::ResizeAll;
            case PlotCursor::Crosshair:
                return CursorShape::Crosshair;
            case PlotCursor::Text:
                // CursorShape has no I-beam; the hand marks "click to place".
                return CursorShape::Hand;
            case PlotCursor::Default:
                break;
        }
        return CursorShape::Arrow;
    }

    void dispatch_cursor()
    {
        if (!cursor_cb)
            return;
        PlotCursor pc = PlotCursor::Default;
#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
            pc = imgui_ui->plot_cursor();   // also knows about UI widgets in the way
        else
#endif
        {
            const bool over =
                pointer_known && input.hit_test_all_axes(pointer_x, pointer_y) != nullptr;
            pc = plot_cursor_for(input.tool_mode(), over, plot_is_panning(input));
        }
        const CursorShape shape = to_cursor_shape(pc);
        if (shape != last_cursor_shape)
        {
            last_cursor_shape = shape;
            cursor_cb(shape);
        }
    }

    // Select a tool: the ImGui UI owns the tool when there is one (nav rail).
    void set_tool(ToolMode mode)
    {
#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
            imgui_ui->set_interaction_mode(mode);
#endif
        input.set_tool_mode(mode);
    }

    // Point ThemeManager::instance() / ui::theme() at this surface's own
    // ThemeManager.  Called on every entry point that may run subsystems
    // reading the redirectable instance, so that several live surfaces (or a
    // temporary one created and destroyed in between) never leave it pointing
    // at another surface's — possibly freed — ThemeManager.
    void make_theme_current() { ui::ThemeManager::set_current(&theme_mgr); }

    // Drop the redirect so it never dangles once this Impl is gone.  Other
    // live surfaces re-register themselves via make_theme_current().
    void release_theme_current() { ui::ThemeManager::set_current(nullptr); }

    // ── HiDPI ───────────────────────────────────────────────────────────
    // With dpi_scale > 1 the figure is laid out in logical pixels
    // (width / dpi_scale) and drawn dpi_scale times larger into the
    // width x height framebuffer, so text, ticks, margins and line widths keep
    // their apparent size and stay sharp (same scheme as the browser canvas).
    // Hosts keep passing input in framebuffer pixels; it is mapped here.
    float layout_scale() const
    {
        const float ps = config.dpi_scale;
        return ps > 1.0f && backend_scales ? ps : 1.0f;
    }
    uint32_t layout_width() const { return logical_extent(config.width, layout_scale()); }
    uint32_t layout_height() const { return logical_extent(config.height, layout_scale()); }
    float    to_layout(float px) const { return px / layout_scale(); }

    // False once the backend refused a pixel scale (it then draws at 1:1).
    bool backend_scales = true;

#ifdef SPECTRA_USE_IMGUI
    std::unique_ptr<ImGuiIntegration> imgui_ui;
    std::unique_ptr<DataInteraction>  data_interaction;

    // Mouse state tracked from inject_* calls, fed to ImGui each frame
    float mouse_x       = -FLT_MAX;
    float mouse_y       = -FLT_MAX;
    bool  mouse_down[5] = {};
    float mouse_wheel   = 0.0f;
    float mouse_wheel_h = 0.0f;
#endif

    bool init()
    {
        backend = std::make_unique<VulkanBackend>();

        if (!backend->init(true /*headless*/))
        {
            SPECTRA_LOG_ERROR("embed", "Failed to initialize Vulkan backend");
            return false;
        }

        backend->set_msaa_samples(config.msaa);
        if (!backend->create_offscreen_framebuffer(config.width, config.height))
        {
            SPECTRA_LOG_ERROR("embed", "Failed to create offscreen framebuffer");
            return false;
        }

        // Register the embed-owned ThemeManager so all subsystems
        // (renderer, overlays, ui::theme()) use it instead of requiring
        // a global fallback singleton.
        make_theme_current();

        renderer = std::make_unique<Renderer>(*backend, theme_mgr);
        if (!renderer->init())
        {
            SPECTRA_LOG_ERROR("embed", "Failed to initialize renderer");
            return false;
        }

        backend->ensure_pipelines();

        // Register all built-in themes and palettes so that set_theme()
        // can actually find the requested theme by name.  Without this
        // the themes_ map is empty and set_theme() silently no-ops,
        // leaving a default (all-black) fallback.
        theme_mgr.ensure_initialized();

        // Force the configured theme BEFORE any rendering so that
        // bg_primary, grid_line, tick_label, series palette colors
        // are all correct from the first frame.
        theme_mgr.set_theme(config.theme);

#ifdef SPECTRA_USE_IMGUI
        // Only initialize ImGui when the user explicitly opts in to UI chrome.
        // Default embed mode is canvas-only — just the plot with Spectra colors.
        if (config.show_imgui_chrome)
        {
            imgui_ui = std::make_unique<ImGuiIntegration>();
            imgui_ui->set_theme_manager(&theme_mgr);
            if (!imgui_ui->init_headless(*backend, config.width, config.height))
            {
                SPECTRA_LOG_WARN("embed",
                                 "ImGui headless init failed — falling back to canvas-only");
                imgui_ui.reset();
            }
            else
            {
                data_interaction = std::make_unique<DataInteraction>();
                data_interaction->set_theme_manager(&theme_mgr);
                imgui_ui->set_data_interaction(data_interaction.get());
                imgui_ui->set_input_handler(&input);
                input.set_data_interaction(data_interaction.get());

                // Route DataInteraction selection callbacks to the
                // EmbedSurface-level callbacks (read dynamically so the host can
                // (re)register them at any time).
                data_interaction->set_on_point_selected(
                    [this](Figure* fig,
                           Axes*,
                           int axes_index,
                           Series*,
                           int    series_index,
                           size_t point_index)
                    {
                        (void)fig;
                        if (point_selected_cb)
                        {
                            const auto& np = data_interaction->nearest_point();
                            point_selected_cb(axes_index,
                                              series_index,
                                              point_index,
                                              np.data_x,
                                              np.data_y);
                        }
                    });
                data_interaction->set_on_series_selected(
                    [this](Figure*, Axes*, int axes_index, Series*, int series_index)
                    {
                        if (series_selected_cb)
                            series_selected_cb(axes_index, series_index);
                    });

                // Apply UI chrome visibility from config
                imgui_ui->get_layout_manager().set_tab_bar_visible(
                    false);   // Always off for embed (single figure)
                apply_chrome();
            }
        }
#endif

        initialized = true;
        SPECTRA_LOG_INFO("embed",
                         "EmbedSurface initialized (" + std::to_string(config.width) + "x"
                             + std::to_string(config.height) + ")");
        return true;
    }

    void shutdown()
    {
        if (!initialized)
        {
            // init() may have registered theme_mgr before failing part-way.
            release_theme_current();
            return;
        }
        make_theme_current();

        if (backend)
        {
            backend->wait_idle();
        }

#ifdef SPECTRA_USE_IMGUI
        data_interaction.reset();
        imgui_ui.reset();
#endif

        // Clear registry before renderer/backend to ensure proper cleanup order
        registry.clear();

        renderer.reset();
        backend.reset();
        initialized = false;
        release_theme_current();
    }

    // Apply UI chrome visibility from config to the live ImGui layer / overlays.
    void apply_chrome() const
    {
#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
        {
            imgui_ui->set_command_bar_visible(config.show_command_bar);
            imgui_ui->set_status_bar_visible(config.show_status_bar);
            imgui_ui->set_nav_rail_visible(config.show_nav_rail);

            auto& lm = imgui_ui->get_layout_manager();
            lm.set_inspector_visible(config.show_inspector);
            if (!config.show_nav_rail)
                lm.set_nav_rail_width(0.0f);
        }
        if (data_interaction)
        {
            data_interaction->set_crosshair(config.show_crosshair);
        }
#endif
        // Legend is rendered by the Vulkan path; apply to the active figure.
        if (active_fig)
            active_fig->legend().visible = config.show_legend;
    }

    void update_input_figure()
    {
        if (!active_fig)
            return;

        active_fig->legend().visible = config.show_legend;

        input.set_figure(active_fig);

        // Set active axes to first 2D axes if available
        if (!active_fig->axes().empty() && active_fig->axes()[0])
        {
            input.set_active_axes(active_fig->axes()[0].get());
        }
        else if (!active_fig->all_axes().empty() && active_fig->all_axes()[0])
        {
            input.set_active_axes_base(active_fig->all_axes()[0].get());
        }

        // Set viewport for the full surface (logical pixels)
        input.set_viewport(0.0f,
                           0.0f,
                           static_cast<float>(layout_width()),
                           static_cast<float>(layout_height()));
    }

    bool render_frame()
    {
        if (!initialized || !active_fig)
            return false;

        // Device lost is unrecoverable: begin_frame() would fail forever, so
        // stop rendering and report failure (logged once, when it happens).
        if (backend->is_device_lost())
            return false;

        make_theme_current();

        // Draw dpi_scale framebuffer pixels per logical pixel (HiDPI).
        const float want_scale = config.dpi_scale > 1.0f ? config.dpi_scale : 1.0f;
        backend->set_pixel_scale(want_scale);
        backend_scales = backend->pixel_scale() == want_scale;
        if (!backend_scales)
            backend->set_pixel_scale(1.0f);
        const float ps = layout_scale();

        // Lay the figure out in logical pixels.
        const uint32_t lw          = layout_width();
        const uint32_t lh          = layout_height();
        active_fig->config_.width  = lw;
        active_fig->config_.height = lh;
        input.set_viewport(0.0f, 0.0f, static_cast<float>(lw), static_cast<float>(lh));

        auto sw = static_cast<float>(lw);
        auto sh = static_cast<float>(lh);

#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
        {
            // Start ImGui frame with current input state
            ImGuiIntegration::HeadlessFrameInput fi{};
            fi.display_w = sw;
            fi.display_h = sh;
            fi.dt        = ui_step();
            fi.mouse_x   = mouse_x;
            fi.mouse_y   = mouse_y;
            for (int i = 0; i < 5; ++i)
                fi.mouse_down[i] = mouse_down[i];
            fi.mouse_wheel   = mouse_wheel;
            fi.mouse_wheel_h = mouse_wheel_h;
            fi.dpi_scale     = ps;

            imgui_ui->new_frame_headless(fi);

            // Consume scroll (one-shot per frame, like GLFW)
            mouse_wheel   = 0.0f;
            mouse_wheel_h = 0.0f;

            // Always hide tab bar for embed (single-figure surface)
            imgui_ui->get_layout_manager().set_tab_bar_visible(false);

            // Pre-compute subplot layout BEFORE build_ui so that legend
            // positions are correct on the very first rendered frame.
            // canvas_rect() is a pure geometry calculation that is valid
            // immediately after new_frame_headless sets the display size.
            {
                const Rect  canvas   = imgui_ui->get_layout_manager().canvas_rect();
                const auto& af_style = active_fig->style();
                Margins     fig_margins;
                fig_margins.left   = af_style.margin_left;
                fig_margins.right  = LayoutManager::plot_margin_right(af_style.margin_right);
                fig_margins.top    = af_style.margin_top;
                fig_margins.bottom = af_style.margin_bottom;
                if (canvas.w > 0.0f && canvas.h > 0.0f)
                {
                    layout_figure(*active_fig, canvas, fig_margins);
                }
            }

            // Build the full UI (command bar, canvas, status bar, overlays)
            imgui_ui->build_ui(*active_fig);
            dispatch_cursor();

            // Update data interaction (cursor readout, crosshair, tooltips)
            if (data_interaction)
            {
                input.refresh_cursor_readout();
                auto readout = input.cursor_readout();
                imgui_ui->set_cursor_data(readout.data_x, readout.data_y, readout.valid);
                data_interaction->update(readout, *active_fig);
                if (readout.over_3d)
                {
                    double     x = 0.0, y = 0.0, z = 0.0;
                    const bool picked = data_interaction->readout_3d(x, y, z);
                    imgui_ui->set_cursor_data_3d(x, y, z, picked);
                }
            }
        }
        else
#endif
        {
            // Fallback: direct layout without ImGui
            active_fig->compute_layout();
        }

        // Fire hover / view-changed callbacks for the active figure.
        dispatch_interaction_events(active_fig);
#ifdef SPECTRA_USE_IMGUI
        dispatch_tooltip();
#endif

        // Series data is uploaded by render_figure_content(), only when a
        // series is dirty or its camera-relative origin drifted (same as the
        // app).  Re-uploading every series here cost O(N) per frame even for
        // unchanged data.

        if (!backend->begin_frame())
        {
            if (backend->is_device_lost())
                SPECTRA_LOG_CRITICAL("embed", "GPU device lost; surface can no longer render");
            else
                SPECTRA_LOG_ERROR("embed", "begin_frame() failed");
#ifdef SPECTRA_USE_IMGUI
            if (imgui_ui)
                ImGui::EndFrame();
#endif
            return false;
        }

        renderer->flush_pending_deletions();

        renderer->set_transparent_background(background_alpha() < 1.0f);
        renderer->begin_render_pass();
        // Canvas-only embeds have no ImGui legend: the renderer draws it.
        bool legend_overlay = false;
#ifdef SPECTRA_USE_IMGUI
        legend_overlay = imgui_ui && data_interaction;
#endif
        renderer->set_legend_overlay_active(legend_overlay);
        renderer->render_figure_content(*active_fig);

        // Flush Vulkan plot text BEFORE ImGui so UI overlays render on top
        renderer->render_text(sw, sh);

#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
        {
            imgui_ui->render(*backend);
        }
#endif

        renderer->end_render_pass();
        backend->end_frame();

        if (backend->is_device_lost())
        {
            SPECTRA_LOG_CRITICAL("embed", "GPU device lost; surface can no longer render");
            return false;
        }

        return true;
    }
};

// ─── EmbedSurface public methods ────────────────────────────────────────────

EmbedSurface::EmbedSurface(const EmbedConfig& config) : impl_(std::make_unique<Impl>())
{
    impl_->config = config;
    impl_->init();
}

EmbedSurface::~EmbedSurface()
{
    if (impl_)
    {
        impl_->shutdown();
    }
}

EmbedSurface::EmbedSurface(EmbedSurface&&) noexcept            = default;
EmbedSurface& EmbedSurface::operator=(EmbedSurface&&) noexcept = default;

bool EmbedSurface::is_valid() const
{
    return impl_ && impl_->initialized;
}

// ── Figure management ───────────────────────────────────────────────────────

Figure& EmbedSurface::figure(const FigureConfig& cfg)
{
    auto  id  = impl_->registry.register_figure(std::make_unique<Figure>(cfg));
    auto* fig = impl_->registry.get(id);

    // Auto-activate first figure
    if (!impl_->active_fig)
    {
        impl_->active_fig    = fig;
        impl_->active_fig_id = id;
        impl_->update_input_figure();
    }

    return *fig;
}

Figure* EmbedSurface::active_figure()
{
    return impl_->active_fig;
}

const Figure* EmbedSurface::active_figure() const
{
    return impl_->active_fig;
}

void EmbedSurface::set_active_figure(Figure* fig)
{
    impl_->active_fig = fig;
    if (fig)
    {
        impl_->active_fig_id = impl_->registry.find_id(fig);
    }
    else
    {
        impl_->active_fig_id = INVALID_FIGURE_ID;
    }
    impl_->update_input_figure();
    impl_->request_redraw();
}

FigureRegistry& EmbedSurface::figure_registry()
{
    return impl_->registry;
}

// ── Rendering ───────────────────────────────────────────────────────────────

bool EmbedSurface::resize(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0)
        return false;

    if (!impl_ || !impl_->initialized)
        return false;

    if (width == impl_->config.width && height == impl_->config.height)
        return true;   // no-op

    impl_->backend->wait_idle();

    if (!impl_->backend->create_offscreen_framebuffer(width, height))
    {
        SPECTRA_LOG_ERROR("embed", "Failed to recreate offscreen framebuffer for resize");
        return false;
    }

    impl_->backend->ensure_pipelines();

    impl_->config.width  = width;
    impl_->config.height = height;

    // Update input viewport (logical pixels)
    impl_->input.set_viewport(0.0f,
                              0.0f,
                              static_cast<float>(impl_->layout_width()),
                              static_cast<float>(impl_->layout_height()));

    SPECTRA_LOG_DEBUG("embed",
                      "Resized to " + std::to_string(width) + "x" + std::to_string(height));
    impl_->request_redraw();
    return true;
}

bool EmbedSurface::render_to_buffer(uint8_t* out_rgba)
{
    if (!out_rgba)
        return false;

    if (!impl_ || !impl_->initialized)
        return false;

    if (!impl_->render_frame())
        return false;

    if (!impl_->backend->readback_framebuffer(out_rgba, impl_->config.width, impl_->config.height))
        return false;
    if (impl_->background_alpha() < 1.0f)
        impl_->finish_translucent(out_rgba,
                                  static_cast<size_t>(impl_->config.width) * impl_->config.height);
    return true;
}

bool EmbedSurface::render_to_image(const VulkanInteropInfo& /*target*/)
{
    if (!impl_ || !impl_->initialized)
        return false;

    if (!impl_->config.enable_vulkan_interop)
    {
        SPECTRA_LOG_ERROR("embed", "render_to_image() called but enable_vulkan_interop is false");
        return false;
    }

    // TODO: Implement Vulkan interop (Step 3 in plan).
    // This requires:
    //   1. Import host's VkImage into a framebuffer
    //   2. Wait on ready_semaphore before rendering
    //   3. Signal finished_semaphore after rendering
    //   4. Handle image layout transitions
    SPECTRA_LOG_WARN("embed", "render_to_image() not yet implemented — use render_to_buffer()");
    return false;
}

// ── Input forwarding ────────────────────────────────────────────────────────

void EmbedSurface::inject_mouse_move(float x, float y)
{
    if (!impl_ || !impl_->initialized)
        return;
    impl_->make_theme_current();
    x = impl_->to_layout(x);
    y = impl_->to_layout(y);
#ifdef SPECTRA_USE_IMGUI
    impl_->mouse_x = x;
    impl_->mouse_y = y;
#endif
    impl_->pointer_x     = static_cast<double>(x);
    impl_->pointer_y     = static_cast<double>(y);
    impl_->pointer_known = true;
    const bool draws     = impl_->pointer_draws();
    impl_->input.on_mouse_move(static_cast<double>(x), static_cast<double>(y));
    impl_->dispatch_cursor();
    if (draws || impl_->pointer_draws())
        impl_->request_redraw();
}

void EmbedSurface::inject_mouse_button(int button, int action, int mods, float x, float y)
{
    if (!impl_ || !impl_->initialized)
        return;
    impl_->make_theme_current();
    x = impl_->to_layout(x);
    y = impl_->to_layout(y);
#ifdef SPECTRA_USE_IMGUI
    impl_->mouse_x = x;
    impl_->mouse_y = y;
    if (button >= 0 && button < 5)
        impl_->mouse_down[button] = (action != 0);   // 0 = release
#endif
    impl_->pointer_x     = static_cast<double>(x);
    impl_->pointer_y     = static_cast<double>(y);
    impl_->pointer_known = true;
    impl_->input.on_mouse_button(button,
                                 action,
                                 mods,
                                 static_cast<double>(x),
                                 static_cast<double>(y));
    impl_->dispatch_cursor();
    impl_->request_redraw();
}

void EmbedSurface::inject_scroll(float dx, float dy, float cursor_x, float cursor_y)
{
    if (!impl_ || !impl_->initialized)
        return;
    impl_->make_theme_current();
#ifdef SPECTRA_USE_IMGUI
    impl_->mouse_wheel += dy;
    impl_->mouse_wheel_h += dx;
#endif
    impl_->input.on_scroll(static_cast<double>(dx),
                           static_cast<double>(dy),
                           static_cast<double>(impl_->to_layout(cursor_x)),
                           static_cast<double>(impl_->to_layout(cursor_y)));
    impl_->request_redraw();
}

void EmbedSurface::inject_key(int key, int action, int mods)
{
    if (!impl_ || !impl_->initialized)
        return;
    impl_->make_theme_current();
#ifdef SPECTRA_USE_IMGUI
    if (impl_->imgui_ui)
        impl_->imgui_ui->add_headless_key_event(key, action != 0, mods);
#endif
    impl_->input.on_key(key, action, mods);
    impl_->request_redraw();
}

void EmbedSurface::inject_char(unsigned int codepoint)
{
    if (!impl_ || !impl_->initialized)
        return;
#ifdef SPECTRA_USE_IMGUI
    impl_->make_theme_current();
    if (impl_->imgui_ui)
    {
        impl_->imgui_ui->add_headless_char(codepoint);
        impl_->request_redraw();
    }
#else
    (void)codepoint;
#endif
}

void EmbedSurface::update(float dt)
{
    if (!impl_ || !impl_->initialized)
        return;
    impl_->make_theme_current();
    impl_->updated_time += std::max(dt, 0.0f);
    bool redraw = impl_->animating();   // also the step that ends an animation
    impl_->input.update(dt);
    redraw = redraw || impl_->animating();
    // The axis margins settle a moment after a pan or zoom.
    const Figure* shown = impl_->active_fig;
    redraw              = redraw || (shown && layout_hold_due(*shown));

    // Drive the per-frame callback for live data / animation.
    if (impl_->frame_cb)
    {
        impl_->frame_time += dt;
        impl_->frame_cb(impl_->frame_time, dt);
        redraw = true;
    }
    if (redraw)
        impl_->request_redraw();
}

// ── Properties ──────────────────────────────────────────────────────────────

uint32_t EmbedSurface::width() const
{
    return impl_ ? impl_->config.width : 0;
}

uint32_t EmbedSurface::height() const
{
    return impl_ ? impl_->config.height : 0;
}

float EmbedSurface::dpi_scale() const
{
    return impl_ ? impl_->config.dpi_scale : 1.0f;
}

void EmbedSurface::set_dpi_scale(float scale)
{
    if (!impl_ || !(scale > 0.0f))
        return;
    impl_->config.dpi_scale = scale;
    impl_->backend_scales   = true;   // re-checked on the next render
    impl_->input.set_viewport(0.0f,
                              0.0f,
                              static_cast<float>(impl_->layout_width()),
                              static_cast<float>(impl_->layout_height()));
    impl_->request_redraw();
}

bool EmbedSurface::cursor_data(double& data_x, double& data_y) const
{
    if (!impl_ || !impl_->initialized)
        return false;
    const auto& r = impl_->input.cursor_readout();
    if (!r.valid)
        return false;
    // The readout holds data coordinates for 2D axes only.
    if (!dynamic_cast<Axes*>(impl_->input.hit_test_all_axes(r.screen_x, r.screen_y)))
        return false;
    data_x = r.data_x;
    data_y = r.data_y;
    return true;
}

float EmbedSurface::background_alpha() const
{
    return impl_ ? impl_->config.background_alpha : 1.0f;
}

void EmbedSurface::set_background_alpha(float alpha)
{
    if (!impl_)
        return;
    impl_->config.background_alpha = alpha;
    impl_->request_redraw();
}

void EmbedSurface::set_theme(const std::string& name)
{
    if (!impl_)
        return;
    impl_->config.theme = name;
    // Apply to this surface's own ThemeManager (not whichever instance is
    // currently registered process-wide).
    impl_->theme_mgr.ensure_initialized();
    impl_->theme_mgr.set_theme(name);
    impl_->request_redraw();
}

std::string EmbedSurface::theme() const
{
    return impl_ ? impl_->theme_mgr.current_theme_name() : std::string{};
}

// ── UI chrome visibility ──────────────────────────────────────────────────────

void EmbedSurface::set_show_command_bar(bool visible)
{
    if (!impl_)
        return;
    impl_->config.show_command_bar = visible;
    impl_->apply_chrome();
    impl_->request_redraw();
}

void EmbedSurface::set_show_status_bar(bool visible)
{
    if (!impl_)
        return;
    impl_->config.show_status_bar = visible;
    impl_->apply_chrome();
    impl_->request_redraw();
}

void EmbedSurface::set_show_nav_rail(bool visible)
{
    if (!impl_)
        return;
    impl_->config.show_nav_rail = visible;
    impl_->apply_chrome();
    impl_->request_redraw();
}

void EmbedSurface::set_show_inspector(bool visible)
{
    if (!impl_)
        return;
    impl_->config.show_inspector = visible;
    impl_->apply_chrome();
    impl_->request_redraw();
}

void EmbedSurface::set_show_legend(bool visible)
{
    if (!impl_)
        return;
    impl_->config.show_legend = visible;
    impl_->apply_chrome();
    impl_->request_redraw();
}

void EmbedSurface::set_show_crosshair(bool visible)
{
    if (!impl_)
        return;
    impl_->config.show_crosshair = visible;
    impl_->apply_chrome();
    impl_->request_redraw();
}

bool EmbedSurface::show_command_bar() const
{
    return impl_ && impl_->config.show_command_bar;
}

bool EmbedSurface::show_status_bar() const
{
    return impl_ && impl_->config.show_status_bar;
}

bool EmbedSurface::show_nav_rail() const
{
    return impl_ && impl_->config.show_nav_rail;
}

bool EmbedSurface::show_inspector() const
{
    return impl_ && impl_->config.show_inspector;
}

bool EmbedSurface::show_legend() const
{
    return impl_ && impl_->config.show_legend;
}

bool EmbedSurface::show_crosshair() const
{
    return impl_ && impl_->config.show_crosshair;
}

// ── Callbacks ───────────────────────────────────────────────────────────────

void EmbedSurface::set_redraw_callback(RedrawCallback cb)
{
    if (impl_)
        impl_->redraw_cb = std::move(cb);
}

void EmbedSurface::set_cursor_change_callback(CursorChangeCallback cb)
{
    if (impl_)
        impl_->cursor_cb = std::move(cb);
}

void EmbedSurface::set_tooltip_callback(TooltipCallback cb)
{
    if (impl_)
        impl_->tooltip_cb = std::move(cb);
}

void EmbedSurface::set_frame_callback(FrameCallback cb)
{
    if (impl_)
        impl_->frame_cb = std::move(cb);
}

void EmbedSurface::clear_frame_callback()
{
    if (impl_)
        impl_->frame_cb = nullptr;
}

void EmbedSurface::reset_frame_clock()
{
    if (impl_)
        impl_->frame_time = 0.0f;
}

float EmbedSurface::frame_time() const
{
    return impl_ ? impl_->frame_time : 0.0f;
}

void EmbedSurface::set_on_point_selected(PointSelectedCallback cb)
{
    if (impl_)
    {
        impl_->point_selected_cb = std::move(cb);
        if (impl_->point_selected_cb)
            impl_->set_tool(ToolMode::Select);
    }
}

void EmbedSurface::set_on_series_selected(SeriesSelectedCallback cb)
{
    if (impl_)
    {
        impl_->series_selected_cb = std::move(cb);
        if (impl_->series_selected_cb)
            impl_->set_tool(ToolMode::Select);
    }
}

void EmbedSurface::set_on_hover(HoverCallback cb)
{
    if (impl_)
        impl_->hover_cb = std::move(cb);
}

void EmbedSurface::set_on_view_changed(ViewChangedCallback cb)
{
    if (impl_)
        impl_->view_changed_cb = std::move(cb);
}

// ── Advanced ────────────────────────────────────────────────────────────────

Backend* EmbedSurface::backend()
{
    return impl_ ? impl_->backend.get() : nullptr;
}

Renderer* EmbedSurface::renderer()
{
    return impl_ ? impl_->renderer.get() : nullptr;
}

}   // namespace spectra
