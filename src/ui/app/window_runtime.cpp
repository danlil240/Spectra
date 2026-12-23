#include "window_runtime.hpp"

#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/frame.hpp>
#include <spectra/logger.hpp>

#include "anim/frame_scheduler.hpp"
#include "core/figure_layout.hpp"
#include "core/layout.hpp"
#include "core/series_columns.hpp"
#include "figure_clock.hpp"
#include "render/renderer.hpp"
#include "series_removal_wiring.hpp"
#include "render/vulkan/vk_backend.hpp"
#include <spectra/figure_registry.hpp>
#include "pointer_move_replay.hpp"
#include "window_ui_context.hpp"
#include "zoom_level.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/input/view_history.hpp"

#include <limits>
#include <vector>

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/window/window_manager.hpp"
    #include "platform/window_system/win32_glfw_hook.hpp"
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/layout/layout_manager.hpp"
    #include "ui/theme/theme.hpp"
#endif

#if defined(SPECTRA_USE_SDL3)
    #include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <span>
#include <string>
#include <utility>

namespace spectra
{

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
namespace
{

void apply_window_size_limits(WindowUIContext& ui_ctx, ImGuiIntegration& imgui_ui)
{
    if (!ui_ctx.glfw_window)
        return;

    const float scale = imgui_ui.display_scale();
    const float min_w = LayoutManager::min_window_width(imgui_ui.is_nav_rail_visible()) * scale;
    const float min_h = LayoutManager::min_window_height(imgui_ui.is_nav_rail_visible(),
                                                         imgui_ui.is_command_bar_visible(),
                                                         imgui_ui.is_status_bar_visible())
                        * scale;

    if (min_w == ui_ctx.applied_min_window_w_ && min_h == ui_ctx.applied_min_window_h_)
        return;

    ui_ctx.applied_min_window_w_ = min_w;
    ui_ctx.applied_min_window_h_ = min_h;

    const int min_wi = static_cast<int>(std::ceil(min_w));
    const int min_hi = static_cast<int>(std::ceil(min_h));

    #ifdef SPECTRA_USE_GLFW
    auto* win = static_cast<GLFWwindow*>(ui_ctx.glfw_window);
    glfwSetWindowSizeLimits(win, min_wi, min_hi, GLFW_DONT_CARE, GLFW_DONT_CARE);

    int ww = 0;
    int wh = 0;
    glfwGetWindowSize(win, &ww, &wh);
    if (ww < min_wi || wh < min_hi)
        glfwSetWindowSize(win, std::max(ww, min_wi), std::max(wh, min_hi));
    #elif defined(SPECTRA_USE_SDL3)
    auto* win = static_cast<SDL_Window*>(ui_ctx.glfw_window);
    SDL_SetWindowMinimumSize(win, min_wi, min_hi);

    int ww = 0;
    int wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    if (ww < min_wi || wh < min_hi)
        SDL_SetWindowSize(win, std::max(ww, min_wi), std::max(wh, min_hi));
    #endif
}

    #if defined(SPECTRA_USE_GLFW) && defined(SPECTRA_USE_IMGUI)
// Windows draws the caption: keep it dark under a dark theme (no-op elsewhere).
void apply_title_bar_theme(WindowUIContext& ui_ctx)
{
    if (!ui_ctx.glfw_window)
        return;
    const int dark = ui::theme().bg_primary.luminance() < 0.5f ? 1 : 0;
    if (dark == ui_ctx.applied_dark_title_bar_)
        return;
    ui_ctx.applied_dark_title_bar_ = dark;
    win32_set_dark_title_bar(static_cast<GLFWwindow*>(ui_ctx.glfw_window), dark != 0);
}
    #endif

}   // namespace
#endif

WindowRuntime::WindowRuntime(Backend& backend, Renderer& renderer, FigureRegistry& registry)
    : backend_(backend), renderer_(renderer), registry_(registry)
{
}

// ─── update ───────────────────────────────────────────────────────────────────
// Per-window update: advance animations, build ImGui UI, compute layout.
void WindowRuntime::update(WindowUIContext& ui_ctx,
                           FrameState&      fs,
                           FrameScheduler&  scheduler,
                           bool             allow_animation_tick,
                           float            animation_dt,
                           FrameProfiler*   profiler
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                           ,
                           WindowManager* /*window_mgr*/
#endif
)
{
    auto* active_figure    = fs.active_figure;
    auto& active_figure_id = fs.active_figure_id;
    auto& has_animation    = fs.has_animation;
    // With the time in which the window waited for its display.
    const float frame_dt = scheduler.dt() + std::exchange(ui_ctx.waited_dt, 0.0f);

#ifdef SPECTRA_USE_IMGUI
    auto& imgui_ui         = ui_ctx.imgui_ui;
    auto& data_interaction = ui_ctx.data_interaction;
    auto& dock_system      = ui_ctx.dock_system;
    auto& timeline_editor  = ui_ctx.timeline_editor;
    auto& mode_transition  = ui_ctx.mode_transition;
    auto& fig_mgr          = *ui_ctx.fig_mgr;

    // Unsaved-changes tracking: edits made since the last frame (input
    // callbacks, the previous build_ui) count as the user's...
    ui_ctx.document.detect_changes();

    // The timeline is advanced further down, once the active figure is synced
    // with the figure manager (see "Timeline clock").

    // Update mode transition animation — only animate camera, never axis limits
    if (active_figure && mode_transition.is_active())
    {
        mode_transition.update(frame_dt);

        Axes3D* ax3d = nullptr;
        for (auto& ax_base : active_figure->all_axes())
        {
            if (ax_base)
            {
                ax3d = dynamic_cast<Axes3D*>(ax_base.get());
                if (ax3d)
                    break;
            }
        }
        if (ax3d)
        {
            Camera interp_cam = mode_transition.interpolated_camera();
            // Set position directly (not via orbit) because the
            // top-down camera is on the Z axis, not an orbit position.
            ax3d->camera().position        = interp_cam.position;
            ax3d->camera().target          = interp_cam.target;
            ax3d->camera().up              = interp_cam.up;
            ax3d->camera().fov             = interp_cam.fov;
            ax3d->camera().ortho_size      = interp_cam.ortho_size;
            ax3d->camera().projection_mode = interp_cam.projection_mode;
            ax3d->camera().near_clip       = interp_cam.near_clip;
            ax3d->camera().far_clip        = interp_cam.far_clip;
            ax3d->camera().distance        = interp_cam.distance;
        }
    }
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // Update interaction animations (animated zoom, inertial pan, auto-fit)
    auto& input_handler = ui_ctx.input_handler;
    input_handler.update(frame_dt);
#endif

#ifdef SPECTRA_USE_IMGUI
    auto sync_active_figure_from_manager = [&]()
    {
        FigureId mgr_active = fig_mgr.active_index();
        if (mgr_active != active_figure_id || active_figure != registry_.get(active_figure_id))
        {
            active_figure_id = mgr_active;
            Figure* fig      = registry_.get(active_figure_id);
            fs.active_figure = fig;
            active_figure    = fig;
            if (active_figure)
            {
                scheduler.set_target_fps(active_figure->anim_.fps);
                has_animation = active_figure->has_animation();
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                input_handler.set_figure(active_figure);
                // Wire FigureViewModel for ViewModel-based limit mutations
                if (ui_ctx.fig_mgr)
                    input_handler.set_figure_view_model(&fig_mgr.active_state());
                else
                    input_handler.set_figure_view_model(nullptr);
                if (!active_figure->axes().empty() && active_figure->axes()[0])
                {
                    input_handler.set_active_axes(active_figure->axes()[0].get());
                    const auto& vp = active_figure->axes()[0]->viewport();
                    input_handler.set_viewport(vp.x, vp.y, vp.w, vp.h);
                }
    #endif
            }
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
            else
            {
                // Last figure closed (start page): drop pointers into it.
                input_handler.set_figure(nullptr);
                input_handler.set_figure_view_model(nullptr);
                input_handler.set_active_axes(nullptr);
            }
    #endif
        }
    };

    // Sync before UI work so build_ui never sees a stale figure pointer.
    sync_active_figure_from_manager();
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // An active axes that died since the last frame: show the live figure's first.
    if (active_figure)
        input_handler.show_first_axes_after_loss(*active_figure);
    #endif
#endif

    // Helper: wire deferred-deletion callbacks on a figure's axes
    // BEFORE the user's on_frame callback can call clear_series().
    // Axes the renderer drew before this ran (a figure made last frame)
    // carry its GPU-only fallback, which this replaces; see
    // series_removal_wiring.hpp.
    auto wire_series_callbacks = [this](Figure* fig)
    {
        wire_series_removed_callbacks(*fig,
                                      [this](const Series* s)
                                      { renderer_.notify_series_removed(s); });
    };

    // Wire callbacks for ALL figures in the window (not just the active one).
    // The active figure's on_frame callback may mutate axes on other figures
    // (e.g. a shared update_all that calls clear_series() on a non-active tab's
    // axes).  Without wiring, those axes' clear_series() never reaches the
    // renderer, leaving its GPU buffers for the removed series.
#ifdef SPECTRA_USE_IMGUI
    for (auto fid : fig_mgr.figure_ids())
    {
        Figure* fig = registry_.get(fid);
        if (fig)
            wire_series_callbacks(fig);
    }
#else
    if (active_figure)
        wire_series_callbacks(active_figure);
#endif

    // Helper: drive animation for a single figure using its own anim_time_.
    // is_active controls whether this figure syncs with the timeline editor.
    auto drive_figure_anim = [&](Figure* fig, bool is_active)
    {
        if (!fig->anim_.on_frame)
            return;

        Frame frame = scheduler.current_frame();
        frame.dt    = animation_dt;

#ifdef SPECTRA_USE_IMGUI
        if (is_active)
        {
            // The timeline playhead IS the active figure's clock (advanced in
            // "Timeline clock" below): scrubbing, stepping, Stop and looping
            // all reach the figure, in either direction.
            const auto tl_state = timeline_editor.playback_state();
            const bool playing =
                tl_state == PlaybackState::Playing || tl_state == PlaybackState::Recording;
            fig->anim_.time   = timeline_editor.playhead();
            frame.elapsed_sec = fig->anim_.time;
            if (!playing)
                frame.dt = 0.0f;
            frame.paused = !playing;
            fig->anim_.on_frame(frame);
        }
        else
        {
            // Non-active animated figure in Split View: respect global timeline
            // play/pause state so Space pauses every visible pane together.
            const auto tl_state = timeline_editor.playback_state();
            const bool playing =
                tl_state == PlaybackState::Playing || tl_state == PlaybackState::Recording;
            if (playing)
                advance_figure_clock(fig->anim_, frame.dt);
            else
                frame.dt = 0.0f;
            frame.elapsed_sec = fig->anim_.time;
            frame.paused      = !playing;
            fig->anim_.on_frame(frame);
        }
#else
        advance_figure_clock(fig->anim_, frame.dt);
        frame.elapsed_sec = fig->anim_.time;
        fig->anim_.on_frame(frame);
#endif

        // Post-callback guard: if on_frame left all axes empty, the callback
        // likely holds dangling Series& references (e.g. knob_demo captures
        // `line` by ref then externally clears).  Kill it to prevent
        // use-after-free on the NEXT frame.  This runs AFTER the callback so
        // that clear_series() + re-add within the same on_frame works fine.
        {
            bool has_any_series = false;
            for (auto& ax : fig->axes())
                if (ax && !ax->series().empty())
                {
                    has_any_series = true;
                    break;
                }
            if (!has_any_series)
            {
                for (auto& ax : fig->all_axes())
                    if (ax && !ax->series().empty())
                    {
                        has_any_series = true;
                        break;
                    }
            }
            if (!has_any_series && !fig->anim_.loop)
            {
                fig->anim_.on_frame = nullptr;
            }
        }
    };

#ifdef SPECTRA_USE_IMGUI
    // ── Timeline clock ──────────────────────────────────────────────────
    // One clock: the timeline playhead.  It is advanced here (loop mode
    // and loop region included) and the active animated
    // figure renders at the playhead in drive_figure_anim().
    {
        const bool figure_animated =
            active_figure && has_animation && static_cast<bool>(active_figure->anim_.on_frame);
        if (!figure_animated)
        {
            ui_ctx.timeline_figure_id = INVALID_FIGURE_ID;
        }
        else if (ui_ctx.timeline_figure_id != active_figure_id)
        {
            // Newly active animated figure (start-up or tab switch): continue
            // from its own clock instead of jumping it to a stale playhead.
            ui_ctx.timeline_figure_id = active_figure_id;
            const float t             = active_figure->anim_.time;
            // Its own end: playing stops there.
            if (active_figure->anim_.duration > 0.0f)
                timeline_editor.set_duration(active_figure->anim_.duration);
            if (t > timeline_editor.duration())
                timeline_editor.set_duration(t + 30.0f);
            timeline_editor.set_playhead(t);
        }

        // An animated figure advances only on animation ticks (vsync gate);
        // any other timeline advances with wall time.
        const float tl_dt =
            figure_animated ? (allow_animation_tick ? animation_dt : 0.0f) : frame_dt;

        // Open-ended animation (no duration set, no looping): grow the
        // timeline ahead of the playhead instead of stopping at its end.
        // Includes figures animated by another process (multiproc app,
        // Python live streaming), which have no on_frame here.
        if (active_figure && has_animation && active_figure->anim_duration() <= 0.0f
            && timeline_editor.loop_mode() == LoopMode::None
            && timeline_editor.playback_state() == PlaybackState::Playing
            && timeline_editor.playhead() + tl_dt >= timeline_editor.duration())
        {
            timeline_editor.set_duration(timeline_editor.duration() + 30.0f);
        }

        timeline_editor.advance(tl_dt);
    }
#endif

    // Drive animation for the active figure
    if (allow_animation_tick && active_figure && has_animation)
    {
        drive_figure_anim(active_figure, /*is_active=*/true);
    }

#ifdef SPECTRA_USE_IMGUI
    // Drive animation for non-active figures visible in split view panes.
    if (allow_animation_tick && dock_system.is_split())
    {
        auto pane_infos = dock_system.get_pane_infos();
        for (const auto& pinfo : pane_infos)
        {
            if (pinfo.figure_index == fs.active_figure_id)
                continue;   // already driven above
            Figure* pfig = registry_.get(pinfo.figure_index);
            if (!pfig || !pfig->anim_.on_frame)
                continue;
            wire_series_callbacks(pfig);
            drive_figure_anim(pfig, /*is_active=*/false);
        }
    }

#endif

#ifdef SPECTRA_USE_IMGUI
    // ...while what the program's on_frame callbacks just did is not.
    ui_ctx.document.absorb_external_changes();
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #ifdef SPECTRA_USE_IMGUI
    // Enforce the window minimum size before the first frame is laid out, so
    // the first rendered frame (and an export requested before it) already has
    // the settled size instead of growing a frame later.  UI-driven changes to
    // the limits are applied again after build_ui() below.
    if (imgui_ui && ui_ctx.applied_min_window_w_ == 0.0f)
        apply_window_size_limits(ui_ctx, *imgui_ui);
    #endif

    // Keep swapchain extent matched to the live framebuffer BEFORE ImGui
    // new_frame so layout zones and GPU rendering share the same dimensions.
    bool     resize_active       = false;
    bool     swapchain_recreated = false;
    uint32_t live_fb_w           = 0;
    uint32_t live_fb_h           = 0;
    {
        auto& needs_resize = ui_ctx.needs_resize;
        // auto& new_width    = ui_ctx.new_width;
        // auto& new_height   = ui_ctx.new_height;
        // Swapchain bookkeeping is Vulkan-only; other backends (WebGPU) have no
        // active window here.
        auto* vk = dynamic_cast<VulkanBackend*>(&backend_);
        auto* aw = vk ? vk->active_window() : nullptr;

        if (aw)
        {
            vk->query_window_framebuffer_size(*aw, live_fb_w, live_fb_h);
            resize_active =
                live_fb_w > 0 && live_fb_h > 0
                && (live_fb_w != vk->swapchain_width() || live_fb_h != vk->swapchain_height());

            // A resize or expose event alone is no reason: the event may be older
            // than the swapchain (render() made it again at the live size), and
            // an uncovered window sends one without a new size.
            const bool want_recreate =
                resize_active || aw->swapchain_dirty || aw->swapchain_invalidated;
            if (want_recreate && live_fb_w > 0 && live_fb_h > 0)
            {
                const uint32_t target_w = live_fb_w;
                const uint32_t target_h = live_fb_h;
                SPECTRA_LOG_DEBUG("resize",
                                  "Recreating swapchain: " + std::to_string(target_w) + "x"
                                      + std::to_string(target_h));
                aw->swapchain_invalidated = false;
                vk->clear_swapchain_dirty();
                backend_.recreate_swapchain(target_w, target_h);
                swapchain_recreated = true;
                resize_active       = false;

                if (active_figure)
                {
                    active_figure->config_.width  = backend_.swapchain_width();
                    active_figure->config_.height = backend_.swapchain_height();
                }
    #ifdef SPECTRA_USE_IMGUI
                if (imgui_ui)
                {
                    imgui_ui->on_swapchain_recreated(*vk);
                }
    #endif
            }
            needs_resize = false;
        }
    }
#endif

    // Start ImGui frame (updates layout manager with current window size).
    fs.imgui_frame_started = false;
#ifdef SPECTRA_USE_IMGUI
    if (imgui_ui)
    {
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        imgui_ui->get_layout_manager().set_resize_active(resize_active || swapchain_recreated);
    #endif
        imgui_ui->new_frame();
        fs.imgui_frame_started = true;
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        // The window system can report a stale DisplaySize for a frame during live resize.
        // Re-read window dimensions and snap layout so chrome zones stay aligned.
        if ((resize_active || swapchain_recreated) && ui_ctx.glfw_window)
        {
            int ww  = 0;
            int wh  = 0;
            int fbw = 0;
            int fbh = 0;
        #ifdef SPECTRA_USE_GLFW
            auto* win = static_cast<GLFWwindow*>(ui_ctx.glfw_window);
            glfwGetWindowSize(win, &ww, &wh);
            glfwGetFramebufferSize(win, &fbw, &fbh);
        #elif defined(SPECTRA_USE_SDL3)
            auto* win = static_cast<SDL_Window*>(ui_ctx.glfw_window);
            SDL_GetWindowSize(win, &ww, &wh);
            SDL_GetWindowSizeInPixels(win, &fbw, &fbh);
        #endif
            if (ww > 0 && wh > 0)
            {
                ImGuiIO& io    = ImGui::GetIO();
                io.DisplaySize = ImVec2(static_cast<float>(ww), static_cast<float>(wh));
                io.DisplayFramebufferScale =
                    ImVec2(static_cast<float>(fbw) / static_cast<float>(ww),
                           static_cast<float>(fbh) / static_cast<float>(wh));
                imgui_ui->update_layout(io.DisplaySize.x, io.DisplaySize.y, 0.0f);
            }
        }
    #endif
    }
#endif

#ifdef SPECTRA_USE_IMGUI
    // Lays out the panes and the axes of the shown figures on the canvas.
    const auto place_figures = [&]()
    {
        const Rect canvas = imgui_ui->get_layout_manager().canvas_rect();

        // Update dock system layout with current canvas bounds
        dock_system.split_view().set_ui_scale(
            imgui_ui->theme_mgr() ? imgui_ui->theme_mgr()->ui_scale() : 1.0f);
        dock_system.update_layout(canvas);

        // The UI scale setting also scales the plot text, tick marks and
        // margins on screen (exports lay out at scale 1).
        const float plot_scale = imgui_ui->theme_mgr() ? imgui_ui->theme_mgr()->ui_scale() : 1.0f;

        if (dock_system.is_split())
        {
            // Per-pane layout: each pane renders its own figure
            auto pane_infos = dock_system.get_pane_infos();
            for (const auto& pinfo : pane_infos)
            {
                {
                    auto* fig = registry_.get(pinfo.figure_index);
                    if (!fig)
                        continue;
                    // Use figure's style margins, clamped to fit pane bounds
                    const auto& fs_style = fig->style();
                    Margins     pane_margins;
                    pane_margins.left =
                        std::min(fs_style.margin_left * plot_scale, pinfo.bounds.w * 0.3f);
                    pane_margins.right =
                        std::min(fs_style.margin_right * plot_scale, pinfo.bounds.w * 0.2f);
                    pane_margins.bottom =
                        std::min(fs_style.margin_bottom * plot_scale, pinfo.bounds.h * 0.3f);
                    pane_margins.top =
                        std::min(fs_style.margin_top * plot_scale, pinfo.bounds.h * 0.2f);

                    // A pane is a fraction of the window: let a subplot
                    // grid shrink to fit it instead of keeping the
                    // full-window minimum row height and cutting off the
                    // bottom rows.
                    const float rows = static_cast<float>(std::max(1, fig->grid_rows()));
                    const float min_sub_h =
                        std::min(fs_style.min_subplot_height,
                                 std::max(60.0f * plot_scale, pinfo.bounds.h / rows * 0.5f));
                    const float origin_y  = pinfo.bounds.y - fig->scroll_offset_y();
                    const float content_h = layout_figure(
                        *fig,
                        Rect{pinfo.bounds.x, origin_y, pinfo.bounds.w, pinfo.bounds.h},
                        pane_margins,
                        min_sub_h,
                        plot_scale);
                    fig->set_content_height(content_h);

                    // Clamp scroll offset to valid range
                    float max_scroll = std::max(0.0f, content_h - pinfo.bounds.h);
                    if (fig->scroll_offset_y() > max_scroll)
                        fig->set_scroll_offset_y(max_scroll);
                    if (fig->scroll_offset_y() < 0.0f)
                        fig->set_scroll_offset_y(0.0f);
                }
            }
        }
        else if (active_figure)
        {
            SplitPane* root = dock_system.split_view().root();
            Rect       cb   = (root && root->is_leaf()) ? root->content_bounds() : canvas;
            // Use figure's style margins for layout
            const auto& af_style = active_figure->style();
            Margins     fig_margins;
            fig_margins.left = af_style.margin_left * plot_scale;
            // Keep the plot clear of the inspector tab on the canvas' right edge.
            fig_margins.right =
                LayoutManager::plot_margin_right(af_style.margin_right * plot_scale);
            fig_margins.top    = af_style.margin_top * plot_scale;
            fig_margins.bottom = af_style.margin_bottom * plot_scale;

            const float min_sub_h = af_style.min_subplot_height;
            const float origin_y  = cb.y - active_figure->scroll_offset_y();
            const float content_h = layout_figure(*active_figure,
                                                  Rect{cb.x, origin_y, cb.w, cb.h},
                                                  fig_margins,
                                                  min_sub_h,
                                                  plot_scale);
            active_figure->set_content_height(content_h);

            // Clamp scroll offset to valid range
            float max_scroll = std::max(0.0f, content_h - cb.h);
            if (active_figure->scroll_offset_y() > max_scroll)
                active_figure->set_scroll_offset_y(max_scroll);
            if (active_figure->scroll_offset_y() < 0.0f)
                active_figure->set_scroll_offset_y(0.0f);
        }
    };
    // The figures on the canvas with their axes, to see whether all have a place.
    const auto shown_grid = [&]()
    {
        std::vector<uintptr_t> grid;
        for (const Figure* fig : shown_figures(ui_ctx, active_figure))
        {
            grid.push_back(reinterpret_cast<uintptr_t>(fig));
            grid.push_back(static_cast<uintptr_t>(fig->grid_rows()));
            grid.push_back(static_cast<uintptr_t>(fig->grid_cols()));
            for (const auto& ax : fig->axes())
                grid.push_back(reinterpret_cast<uintptr_t>(ax.get()));
            for (const auto& ax : fig->all_axes())
                grid.push_back(reinterpret_cast<uintptr_t>(ax.get()));
        }
        return grid;
    };
    std::vector<uintptr_t> placed_grid;
    if (imgui_ui)
    {
        // Before build_ui(): the legend, data tips and other overlays it draws
        // use the axes' places of this frame, the ones the plot is drawn at.
        ImGuiIO& io     = ImGui::GetIO();
        auto&    layout = imgui_ui->get_layout_manager();
        layout.set_tab_bar_visible(false);
        layout.set_nav_rail_visible(imgui_ui->is_nav_rail_visible());
        imgui_ui->update_layout(io.DisplaySize.x, io.DisplaySize.y, io.DeltaTime);
        place_figures();
        placed_grid = shown_grid();
    }
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // Update input handler with current active axes viewport
    if (active_figure && !active_figure->axes().empty() && active_figure->axes()[0])
    {
        auto& vp = active_figure->axes()[0]->viewport();
        input_handler.set_viewport(vp.x, vp.y, vp.w, vp.h);
    }
#endif

#ifdef SPECTRA_USE_IMGUI
    // Build ImGui UI (new_frame was already called above before layout computation)
    if (imgui_ui && fs.imgui_frame_started)
    {
        if (profiler)
            profiler->begin_stage("imgui_build");
        // Labels ellipsized in the previous frame (hover shows the full text).
        imgui_ui->set_truncated_text_regions(renderer_.truncated_text_regions());
        imgui_ui->set_plot_label_regions(renderer_.plot_label_regions());
        if (active_figure)
            imgui_ui->build_ui(*active_figure, &fig_mgr.active_state());
        else
            imgui_ui->build_empty_ui();

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        apply_window_size_limits(ui_ctx, *imgui_ui);
    #endif
    #if defined(SPECTRA_USE_GLFW) && defined(SPECTRA_USE_IMGUI)
        apply_title_bar_theme(ui_ctx);
    #endif

        // Old TabBar is replaced by unified pane tab headers
        // (drawn by draw_pane_tab_headers in ImGuiIntegration)
        // Always hide the layout manager's tab bar zone so canvas
        // extends into that space — pane headers draw in the canvas area.
        imgui_ui->get_layout_manager().set_tab_bar_visible(false);

        // Handle interaction state from UI — Home restores original view
        if (active_figure && imgui_ui->should_reset_view())
        {
            auto&     active_vm   = fig_mgr.active_state();
            ViewState home_before = InputHandler::capture_figure_view(*active_figure);
            ViewState home_after  = home_before;
            for (auto& ax : active_figure->axes_mut())
                if (ax)
                    ui_ctx.input_handler.fit_axes(ax.get(),
                                                  home_after,
                                                  active_vm.home_limits_for(ax.get()));
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
            // One Back / Forward entry and undo step, one group with the 3D
            // reset below.
            ui_ctx.undo_mgr.begin_group("Restore original view");
            ui_ctx.input_handler.record_view_change(active_figure,
                                                    "Restore original view",
                                                    std::move(home_before),
                                                    std::move(home_after));
    #endif
            // 3D axes (subplot3d populates all_axes only): their framing and
            // camera are document state, so the reset is an edit step.
            bool has_3d = false;
            for (const auto& ax_base : active_figure->all_axes())
                if (ax_base && dynamic_cast<const Axes3D*>(ax_base.get()))
                    has_3d = true;
            if (has_3d)
                edit(&ui_ctx.undo_mgr,
                     *active_figure,
                     "Restore original view",
                     [active_figure, &active_vm]()
                     {
                         for (auto& ax_base : active_figure->all_axes_mut())
                         {
                             if (auto* ax3d = dynamic_cast<Axes3D*>(ax_base.get()))
                             {
                                 ax3d->auto_fit();
                                 active_vm.restore_home_camera(*ax3d);
                             }
                         }
                     });
    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
            ui_ctx.undo_mgr.end_group();
    #endif
            imgui_ui->clear_reset_view();
        }

        // ImGuiIntegration owns the tool (nav rail, tool.* commands and their
        // keys all go through set_interaction_mode); keep the input handler in
        // step with it.
        input_handler.set_tool_mode(imgui_ui->get_interaction_mode());

        // A pointer move that went to a window because ImGui still saw the
        // pointer over it reaches the plot now that ImGui has let go, so the
        // hover tooltip shows without another move.
        if (ui_ctx.event_cursor_valid)
            replay_pending_pointer_move(
                ui_ctx.pointer_move_pending,
                ui_ctx.event_cursor_x,
                ui_ctx.event_cursor_y,
                ui_ctx.cmd_palette.is_open(),
                *imgui_ui,
                input_handler,
                [&](double px, double py)
                {
                    if (!dock_system.is_split())
                        return;
                    SplitPane* root = dock_system.split_view().root();
                    SplitPane* pane =
                        root ? root->find_at_point(static_cast<float>(px), static_cast<float>(py))
                             : nullptr;
                    if (pane && pane->is_leaf())
                        if (Figure* pfig = registry_.get(pane->figure_index()))
                            input_handler.set_figure(pfig);
                });

        // Feed cursor data to status bar (current limits: live data scrolls
        // under a still pointer)
        input_handler.refresh_cursor_readout();
        auto readout = input_handler.cursor_readout();
        imgui_ui->set_cursor_data(readout.data_x, readout.data_y, readout.valid);

        // Update data interaction layer (nearest-point query, tooltip state)
        if (active_figure && data_interaction)
        {
            // Hover works in every visible pane; a drag stays with its own.
            Figure* pointed = active_figure;
            if (!input_handler.is_any_drag_active())
                pointed = imgui_ui
                              ->canvas_spot_at(*active_figure,
                                               static_cast<float>(readout.screen_x),
                                               static_cast<float>(readout.screen_y))
                              .figure;
            data_interaction->update(readout, *active_figure, pointed);
            // Over a 3D axes the status bar shows the picked point's X/Y/Z.
            if (readout.over_3d)
            {
                double     x = 0.0, y = 0.0, z = 0.0;
                const bool picked = data_interaction->readout_3d(x, y, z);
                imgui_ui->set_cursor_data_3d(x, y, z, picked);
            }
        }

        // Feed zoom level (approximate: based on data bounds vs view)
        // Cache data_range to avoid O(n) minmax_element scan every frame.
        // Zoom cache is per-figure (stored in ViewModel) so switching tabs
        // doesn't share stale cache between different figures.
        if (active_figure && !active_figure->axes().empty() && active_figure->axes()[0])
        {
            auto& ax           = active_figure->axes()[0];
            auto  xlim         = ax->x_limits();
            auto  ylim         = ax->y_limits();
            float view_range   = xlim.max - xlim.min;
            float view_range_y = ylim.max - ylim.min;

            auto& zoom_vm = fig_mgr.active_state();

            // Invalidate cache when series count changes or any series is dirty
            size_t series_count = ax->series().size();
            bool   needs_recompute =
                !zoom_vm.zoom_cache_valid() || series_count != zoom_vm.cached_zoom_series_count();
            if (!needs_recompute)
            {
                for (auto& s : ax->series())
                {
                    if (s && s->is_dirty())
                    {
                        needs_recompute = true;
                        break;
                    }
                }
            }

            if (needs_recompute)
            {
                float data_min   = std::numeric_limits<float>::infinity();
                float data_max   = -std::numeric_limits<float>::infinity();
                float data_y_min = std::numeric_limits<float>::infinity();
                float data_y_max = -std::numeric_limits<float>::infinity();
                for (auto& s : ax->series())
                {
                    // Reference lines (axhline/axvline) span +-1e12: not data.
                    if (!s || s->is_reference_line())
                        continue;
                    // Also drops sentinel endpoints of reference lines that
                    // arrived as plain series (Python hline over IPC).
                    const auto accumulate = [&](const auto& points)
                    {
                        const detail::SeriesColumns& c = points.columns();
                        accumulate_zoom_extent(c.x(),
                                               c.x_bounds(points.x_offset()),
                                               data_min,
                                               data_max);
                        accumulate_zoom_extent(c.y(),
                                               c.y_bounds(points.y_offset()),
                                               data_y_min,
                                               data_y_max);
                    };
                    if (auto* ls = dynamic_cast<LineSeries*>(s.get()))
                        accumulate(*ls);
                    else if (auto* sc = dynamic_cast<ScatterSeries*>(s.get()))
                        accumulate(*sc);
                }
                zoom_vm.set_zoom_cache(data_min, data_max, series_count);
                zoom_vm.set_zoom_cache_y(data_y_min, data_y_max);
            }

            float data_range   = zoom_vm.cached_data_max() - zoom_vm.cached_data_min();
            float data_range_y = zoom_vm.cached_data_y_max() - zoom_vm.cached_data_y_min();
            // 100% = the autoscaled view (which includes padding), not the raw
            // extent.  No finite data extent (e.g. only reference lines):
            // nothing to compare the view with, so the level is 1.  Y counts
            // too: a Y-only zoom showed no chip at all (S3-17).
            const double pad =
                ax->autoscale_mode() == AutoscaleMode::Tight ? 0.0 : AUTOSCALE_PAD_FRACTION;
            imgui_ui->set_zoom_level(
                static_cast<float>(zoom_level_for_ranges(data_range, view_range, pad)));
            imgui_ui->set_zoom_level_y(
                static_cast<float>(zoom_level_for_ranges(data_range_y, view_range_y, pad)));
        }

        // Always hide old tab bar — unified pane tab headers handle all tabs
        imgui_ui->get_layout_manager().set_tab_bar_visible(false);

        if (profiler)
            profiler->end_stage("imgui_build");
    }
#endif

#ifdef SPECTRA_USE_IMGUI
    // Flush deferred series removals AFTER build_ui finishes.
    // Commands like series.delete/cut (fired during glfwPollEvents) defer
    // the actual remove_series call so:
    //   1. User on_frame callbacks (raw Series& refs) run safely
    //   2. build_ui / tooltips can still read series data
    // Now that all reads are done, perform the actual destruction.
    if (imgui_ui)
        imgui_ui->flush_deferred_series_removals();
    // Undo and redo of structure steps (ui/commands/ops_undo.hpp) waited
    // for this point too: nothing reads the figures' series now.
    if (ui_ctx.ops_undo && ui_ctx.ops_undo->apply_deferred())
        ui_ctx.undo_mgr.trim();

    FigureId prev_dock_active = dock_system.active_figure_index();

    // Process queued figure operations (create, close, switch)
    fig_mgr.process_pending();

    // build_ui() can switch figures directly (e.g. duplicate), so sync again
    // after processing queued operations.
    sync_active_figure_from_manager();

    // Sync root pane's figure_indices_ with actual figures when not split.
    // The unified pane tab headers always read from the root pane.
    if (!dock_system.is_split())
    {
        SplitPane* root = dock_system.split_view().root();
        if (root && root->is_leaf())
        {
            // Ensure root has exactly the right figures
            const auto& current         = root->figure_indices();
            const auto& mgr_ids         = fig_mgr.figure_ids();
            bool        needs_sync_dock = (current.size() != mgr_ids.size());
            if (!needs_sync_dock)
            {
                for (auto id : mgr_ids)
                {
                    if (!root->has_figure(id))
                    {
                        needs_sync_dock = true;
                        break;
                    }
                }
            }
            if (needs_sync_dock)
            {
                // Rebuild figure_indices_ to match actual figures
                while (root->figure_count() > 0)
                {
                    root->remove_figure(root->figure_indices().back());
                }
                for (auto id : mgr_ids)
                {
                    root->add_figure(id);
                }
            }
            // Sync active tab
            size_t active = fig_mgr.active_index();

            // If the active figure is being torn off, switch to the next
            // available figure so the source window shows different content.
            if (imgui_ui)
            {
                FigureId tearoff = imgui_ui->tearoff_figure();
                if (tearoff != INVALID_FIGURE_ID && active == tearoff)
                {
                    for (auto id : mgr_ids)
                    {
                        if (id != tearoff)
                        {
                            active = id;
                            break;
                        }
                    }
                }
            }

            dock_system.set_active_figure_index(active);
            for (size_t li = 0; li < root->figure_indices().size(); ++li)
            {
                if (root->figure_indices()[li] == active)
                {
                    root->set_active_local_index(li);
                    break;
                }
            }
        }
    }
    else
    {
        FigureId active = fig_mgr.active_index();
        if (active != INVALID_FIGURE_ID && !dock_system.split_view().is_figure_visible(active))
        {
            SplitPane* target_pane = dock_system.split_view().pane_for_figure(prev_dock_active);
            if (!target_pane)
            {
                auto panes = dock_system.split_view().all_panes();
                if (!panes.empty())
                    target_pane = panes.front();
            }

            if (target_pane)
            {
                target_pane->add_figure(active);
                for (size_t li = 0; li < target_pane->figure_indices().size(); ++li)
                {
                    if (target_pane->figure_indices()[li] == active)
                    {
                        target_pane->set_active_local_index(li);
                        break;
                    }
                }
                dock_system.set_active_figure_index(active);
            }
        }
    }
#endif

    // A pane, figure or subplot that is new since build_ui() has no place yet.
    // Everything else the UI changed (a panel opened, a splitter dragged) moves
    // the plot and its overlays together in the next frame.
    {
        if (profiler)
            profiler->begin_stage("scene_update");
#ifdef SPECTRA_USE_IMGUI
        if (imgui_ui)
        {
            if (shown_grid() != placed_grid)
                place_figures();
        }
        else if (active_figure)
        {
            active_figure->compute_layout();
        }
#else
        if (active_figure)
            active_figure->compute_layout();
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        // Update input handler with visible canvas height for page scroll
        if (active_figure)
        {
    #ifdef SPECTRA_USE_IMGUI
            if (imgui_ui)
            {
                const Rect canvas = imgui_ui->get_layout_manager().canvas_rect();
                ui_ctx.input_handler.set_visible_height(canvas.h);

                SplitPane* root = dock_system.split_view().root();
                const Rect interaction =
                    (root && root->is_leaf()) ? root->content_bounds() : canvas;
                ui_ctx.input_handler.set_interaction_rect(interaction);
            }
    #endif
        }
#endif
        if (profiler)
            profiler->end_stage("scene_update");
    }

#ifdef SPECTRA_USE_IMGUI
    // UI edits of this frame (build_ui, queued figure create/close) are the
    // user's; mirror the result on the figure view models and autosave.
    ui_ctx.document.detect_changes();
    for (FigureId id : fig_mgr.figure_ids())
        fig_mgr.mark_modified(id, ui_ctx.document.is_figure_modified(id));
#endif
}

std::vector<Figure*> WindowRuntime::shown_figures(WindowUIContext& ui_ctx, Figure* active_figure)
{
    std::vector<Figure*> shown;
    if (active_figure)
        shown.push_back(active_figure);
#ifdef SPECTRA_USE_IMGUI
    if (ui_ctx.fig_mgr && ui_ctx.dock_system.is_split())
        for (const auto& pane : ui_ctx.dock_system.get_pane_infos())
        {
            Figure* f = ui_ctx.fig_mgr->registry().get(pane.figure_index);
            if (f && std::find(shown.begin(), shown.end(), f) == shown.end())
                shown.push_back(f);
        }
#else
    (void)ui_ctx;
#endif
    return shown;
}

bool WindowRuntime::background_tick(WindowUIContext& ui_ctx, Figure* active_figure)
{
    bool redraw = false;
#ifdef SPECTRA_USE_IMGUI
    // The idle loop skips update() but still wakes at least every 100 ms, so
    // the autosave debounce fires after the last edit.
    ui_ctx.document.tick_autosave();
    (void)active_figure;
#else
    (void)active_figure;
#endif
    if (!ui_ctx.has_background_ticks())
        return redraw;
#ifdef SPECTRA_USE_IMGUI
    // What a plugin's tick changes (live samples) is not the user's edit;
    // edits made before it are.
    ui_ctx.document.detect_changes();
#endif
    if (ui_ctx.run_background_ticks())
        redraw = true;
#ifdef SPECTRA_USE_IMGUI
    ui_ctx.document.absorb_external_changes();
#endif
    return redraw;
}

// ─── render ───────────────────────────────────────────────────────────────────
// Render one window: begin_frame, render pass, figure content, ImGui, end_frame.
// Returns true if the frame was successfully presented.
bool WindowRuntime::render(WindowUIContext& ui_ctx, FrameState& fs, FrameProfiler* profiler)
{
#ifdef SPECTRA_USE_IMGUI
    // Drawing resolves theme colours on the series; that is not an edit.
    struct AbsorbOnExit
    {
        DocumentSession& doc;
        ~AbsorbOnExit() { doc.absorb_external_changes(); }
    } absorb_on_exit{ui_ctx.document};
#endif
    auto* active_figure       = fs.active_figure;
    auto& imgui_frame_started = fs.imgui_frame_started;

    // Render frame. If begin_frame fails (OUT_OF_DATE), recreate and
    // retry once so we present content immediately (no black-flash gap).
    if (profiler)
        profiler->begin_stage("begin_frame");
    bool frame_ok = backend_.begin_frame(profiler);
    if (profiler)
        profiler->end_stage("begin_frame");

    if (!frame_ok)
    {
#ifdef SPECTRA_USE_IMGUI
        if (imgui_frame_started)
        {
            ImGui::EndFrame();
            imgui_frame_started = false;
        }
#endif
        // Device lost is unrecoverable: never try to recreate the swapchain
        // on a lost device.  The session loop sees is_device_lost() and exits.
        if (backend_.is_device_lost())
            return false;

        // Only attempt swapchain recreation if it was actually invalidated
        // (OUT_OF_DATE).  Fence/acquire timeouts just mean this window is
        // temporarily busy — skip it without recreation.
        auto* vk = dynamic_cast<VulkanBackend*>(&backend_);
        auto* aw = vk ? vk->active_window() : nullptr;
        if (aw && !aw->swapchain_invalidated)
            return false;   // Timeout — just skip this window

        // Swapchain truly unusable — recreate and retry
        uint32_t target_w = 0;
        uint32_t target_h = 0;
        if (aw)
        {
            vk->query_window_framebuffer_size(*aw, target_w, target_h);
        }
        if (target_w == 0 || target_h == 0)
        {
            if (aw)
            {
                target_w = aw->pending_width;
                target_h = aw->pending_height;
            }
        }
        if (aw && target_w > 0 && target_h > 0)
        {
            SPECTRA_LOG_DEBUG("resize",
                              "OUT_OF_DATE, recreating: " + std::to_string(target_w) + "x"
                                  + std::to_string(target_h));
            if (profiler)
                profiler->increment_counter("swapchain_recreate");
            aw->swapchain_invalidated = false;
            backend_.recreate_swapchain(target_w, target_h);
            vk->clear_swapchain_dirty();
            if (active_figure)
            {
                active_figure->config_.width  = backend_.swapchain_width();
                active_figure->config_.height = backend_.swapchain_height();
            }
            ui_ctx.needs_resize = false;
#ifdef SPECTRA_USE_IMGUI
            if (ui_ctx.imgui_ui)
            {
                ui_ctx.imgui_ui->on_swapchain_recreated(*vk);
            }
#endif
            // UI was built for the pre-recreate layout — skip this frame so the
            // next update tick rebuilds chrome at the correct size.
            return false;
        }
    }

    if (frame_ok)
    {
        // Release resources retired a few frames ago.
        renderer_.flush_pending_deletions();

        bool pass_begun = false;
#ifdef SPECTRA_USE_IMGUI
        // The start page (no figure) has the colour of the app, not of a plot.
        if (!active_figure && ui_ctx.imgui_ui && ui_ctx.imgui_ui->theme_mgr())
        {
            const auto& page = ui_ctx.imgui_ui->theme_mgr()->colors().bg_primary;
            renderer_.begin_render_pass(Color(page.r, page.g, page.b, 1.0f));
            pass_begun = true;
        }
#endif
        if (!pass_begun)
            renderer_.begin_render_pass();

        // The ImGui overlay (when present) draws the interactive legend on top
        // of this frame; otherwise the renderer draws it (headless export).
        bool legend_overlay = false;
#ifdef SPECTRA_USE_IMGUI
        legend_overlay = ui_ctx.imgui_ui && ui_ctx.imgui_ui->data_interaction();
#endif
        renderer_.set_legend_overlay_active(legend_overlay);
        // Without the ImGui legend the renderer draws it; hovering its "+N more"
        // cell then shows a tooltip naming the hidden entries.
        const auto& pointer = ui_ctx.input_handler.cursor_readout();
        if (!legend_overlay && pointer.in_window)
            renderer_.set_pointer(static_cast<float>(pointer.screen_x),
                                  static_cast<float>(pointer.screen_y));
        else
            renderer_.clear_pointer();

#ifdef SPECTRA_USE_IMGUI
        // Pass selected series to the renderer for GPU-rendered highlight
        if (ui_ctx.imgui_ui)
        {
            const auto& sel = ui_ctx.imgui_ui->selection_context();
            if (sel.type == ui::SelectionType::Series && !sel.selected_series.empty())
            {
                std::vector<const Series*> sel_ptrs;
                sel_ptrs.reserve(sel.selected_series.size());
                for (const auto& e : sel.selected_series)
                {
                    const Series* s = e.series;
                    if (s)
                        sel_ptrs.push_back(s);
                }
                renderer_.set_selected_series(sel_ptrs);
            }
            else
            {
                renderer_.clear_selected_series();
            }
        }
        // Hovering a legend entry fades the other series of its axes.
        if (ui_ctx.data_interaction && active_figure)
            renderer_.set_dimmed_series(
                ui_ctx.data_interaction->legend().dimmed_series(*active_figure));
        else
            renderer_.set_dimmed_series({});
#endif

        if (profiler)
            profiler->begin_stage("cmd_record");
#ifdef SPECTRA_USE_IMGUI
        auto& dock_system = ui_ctx.dock_system;
        if (active_figure && dock_system.is_split())
        {
            uint32_t sw_u       = backend_.swapchain_width();
            uint32_t sh_u       = backend_.swapchain_height();
            auto     sw_f       = static_cast<float>(sw_u);
            auto     sh_f       = static_cast<float>(sh_u);
            auto     pane_infos = dock_system.get_pane_infos();
            for (const auto& pinfo : pane_infos)
            {
                Figure* pfig = registry_.get(pinfo.figure_index);
                if (pfig)
                {
                    // All split-pane figures share the same swapchain and must
                    // use its dimensions for viewport/scissor clipping.  Only
                    // the active figure is updated elsewhere; non-active figures
                    // would retain stale dimensions, causing the rightmost pane
                    // to be clipped (title flicker during zoom).
                    pfig->config_.width  = sw_u;
                    pfig->config_.height = sh_u;
                    // Pass FigureViewModel for ViewModel-based rendering
                    FigureViewModel* pane_vm = nullptr;
                    if (ui_ctx.fig_mgr)
                        pane_vm = &ui_ctx.fig_mgr->state(pinfo.figure_index);
                    renderer_.render_figure_content(*pfig, pane_vm);
                    // Flush text per-figure so that each pane's title, tick
                    // labels, and axis labels are drawn immediately after its
                    // geometry.  Batching all panes' text into a single deferred
                    // flush caused the rightmost/bottom pane's title to flicker
                    // during zoom — the later pane's geometry pipeline state
                    // (UBO ring offset, viewport) could interfere with the
                    // combined text draw.
                    renderer_.render_text(sw_f, sh_f);
                }
            }
        }
        else if (active_figure)
        {
            active_figure->config_.width  = backend_.swapchain_width();
            active_figure->config_.height = backend_.swapchain_height();
            // Pass FigureViewModel for ViewModel-based rendering
            FigureViewModel* active_vm = nullptr;
            if (ui_ctx.fig_mgr)
                active_vm = &ui_ctx.fig_mgr->active_state();
            renderer_.render_figure_content(*active_figure, active_vm);
        }
#else
        if (active_figure)
        {
            // Pass FigureViewModel when available
            FigureViewModel* active_vm = nullptr;
            if (ui_ctx.fig_mgr)
                active_vm = &ui_ctx.fig_mgr->active_state();
            renderer_.render_figure_content(*active_figure, active_vm);
        }
#endif
        if (profiler)
            profiler->end_stage("cmd_record");

            // Scene render callbacks — let an add-on (the ROS 2 one) issue GPU
            // draw calls for 3D scene content during the active Vulkan render
            // pass, before ImGui overlays.
#ifdef SPECTRA_USE_IMGUI
        if (ui_ctx.imgui_ui)
        {
            ui_ctx.imgui_ui->for_each_scene_render_callback(
                [this](const ImGuiIntegration::SceneRenderCallback& cb) { cb(renderer_); });
        }
#endif

        // Flush Vulkan plot text BEFORE ImGui so that UI overlays (command
        // palette, inspector, menus) render on top of plot labels.
        // The ImGui canvas ##window uses NoBackground so it won't overwrite text.
        // Split view already flushes text per pane above; a second flush is redundant.
#ifdef SPECTRA_USE_IMGUI
        if (!(dock_system.is_split() && active_figure))
#endif
        {
            auto sw = static_cast<float>(backend_.swapchain_width());
            auto sh = static_cast<float>(backend_.swapchain_height());
            renderer_.render_text(sw, sh);
        }

#ifdef SPECTRA_USE_IMGUI
        // Only render ImGui if we have a valid frame (not a retry frame
        // where we already ended the ImGui frame)
        auto* vk_imgui = dynamic_cast<VulkanBackend*>(&backend_);
        if (ui_ctx.imgui_ui && imgui_frame_started && vk_imgui)
        {
            if (profiler)
                profiler->begin_stage("imgui_render");
            ui_ctx.imgui_ui->render(*vk_imgui);
            if (profiler)
                profiler->end_stage("imgui_render");
        }
#endif

        renderer_.end_render_pass();
        if (profiler)
            profiler->begin_stage("end_frame");
        backend_.end_frame(profiler);
        if (profiler)
            profiler->end_stage("end_frame");

        // Post-present recovery: if vkQueuePresentKHR returned OUT_OF_DATE,
        // the swapchain is permanently invalidated (Vulkan spec). Recreate
        // now so the next frame's begin_frame() starts with a valid swapchain
        // instead of entering the recovery path every frame (infinite loop).
        {
            auto* vk_post = dynamic_cast<VulkanBackend*>(&backend_);
            auto* aw_post = vk_post ? vk_post->active_window() : nullptr;
            if (aw_post && aw_post->swapchain_invalidated)
            {
                aw_post->swapchain_invalidated = false;
                uint32_t rw                    = aw_post->swapchain.extent.width;
                uint32_t rh                    = aw_post->swapchain.extent.height;
                vk_post->query_window_framebuffer_size(*aw_post, rw, rh);
                SPECTRA_LOG_DEBUG("resize",
                                  "Post-present OUT_OF_DATE, recreating: " + std::to_string(rw)
                                      + "x" + std::to_string(rh));
                backend_.recreate_swapchain(rw, rh);
                vk_post->clear_swapchain_dirty();
                if (active_figure)
                {
                    active_figure->config_.width  = backend_.swapchain_width();
                    active_figure->config_.height = backend_.swapchain_height();
                }
                ui_ctx.needs_resize = false;
#ifdef SPECTRA_USE_IMGUI
                if (ui_ctx.imgui_ui)
                {
                    ui_ctx.imgui_ui->on_swapchain_recreated(*vk_post);
                }
#endif
            }
        }
    }

    return frame_ok;
}

}   // namespace spectra
