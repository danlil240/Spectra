#include "session_runtime.hpp"

#include <spectra/axes.hpp>
#include <spectra/event_bus.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "anim/frame_scheduler.hpp"
#include "core/fine_clock.hpp"
#include "render/pixel_scale.hpp"
#include "render/renderer.hpp"
#include "render/vulkan/vk_backend.hpp"
#include "ui/commands/command_queue.hpp"
#include <spectra/figure_registry.hpp>
#include "ui/input/input.hpp"
#include "window_ui_context.hpp"
#include "window_ui_context_runtime.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/window/window_manager.hpp"
#endif

#ifdef SPECTRA_USE_SDL3
    #include <SDL3/SDL.h>
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/imgui/field_focus.hpp"
    #include "ui/imgui/nav_request.hpp"
    #include "ui/imgui/platform_windows.hpp"
    #include "ui/theme/theme_imgui.hpp"
    #include "ui/workspace/document_tracker.hpp"
    #include "ui/workspace/view_state.hpp"
    #include <cmath>
#endif

#include <algorithm>
#include <cmath>
#include <chrono>
#include <string>
#include <thread>
#include <utility>

namespace spectra
{

SessionRuntime::SessionRuntime(Backend& backend, Renderer& renderer, FigureRegistry& registry)
    : backend_(backend), renderer_(renderer), registry_(registry),
      win_rt_(backend, renderer, registry)
{
}

SessionRuntime::~SessionRuntime() = default;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
namespace
{
std::vector<WindowUIContext*> open_window_contexts(const WindowManager* window_mgr)
{
    std::vector<WindowUIContext*> open;
    if (window_mgr)
        for (const auto* wctx : window_mgr->windows())
            if (wctx->ui_ctx)
                open.push_back(wctx->ui_ctx.get());
    return open;
}

    #ifdef SPECTRA_USE_IMGUI
void add_hash(uint64_t& h, uint64_t v)
{
    h = (h ^ v) * 1099511628211ull;   // FNV-1a
}

// The figures on screen in a window with their data, styles and views.
uint64_t shown_content(WindowContext& w, FigureRegistry& registry)
{
    uint64_t h = 1469598103934665603ull;
    if (!w.ui_ctx)
        return h;
    for (const Figure* fig :
         WindowRuntime::shown_figures(*w.ui_ctx, registry.get(w.active_figure_id)))
    {
        add_hash(h, figure_fingerprint(*fig));
        add_hash(h, view_fingerprint({fig}));
    }
    return h;
}

bool shows_figure(WindowContext& w, FigureRegistry& registry, FigureId id)
{
    // A window without tabs shows the figure it has.
    if (!w.ui_ctx)
        return true;
    const auto shown = WindowRuntime::shown_figures(*w.ui_ctx, registry.get(w.active_figure_id));
    return std::find(shown.begin(), shown.end(), registry.get(id)) != shown.end();
}

uint64_t shown_in_all(WindowManager& windows, FigureRegistry& registry)
{
    uint64_t h = 1469598103934665603ull;
    for (auto* w : windows.windows())
        add_hash(h, shown_content(*w, registry));
    return h;
}
    #endif
}   // namespace
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
void SessionRuntime::pump_interactive_frame(FrameScheduler& scheduler,
                                            CommandQueue&   cmd_queue,
                                            WindowManager*  window_mgr,
                                            FrameState&     frame_state)
{
    if (!window_mgr || interactive_pump_depth_ > 0)
        return;

    // The mouse can send a thousand moves per second.  A resize makes the swapchain
    // again for every frame, and without vsync nothing else limits the frames.
    const bool resizing = std::ranges::any_of(window_mgr->windows(),
                                              [](const WindowContext* w)
                                              { return w->needs_resize || w->swapchain_dirty; });
    const auto apart    = std::chrono::milliseconds(
        resizing || scheduler.mode() != FrameScheduler::Mode::VSync ? 8 : 1);
    const auto now = std::chrono::steady_clock::now();
    if (last_interactive_pump_ != std::chrono::steady_clock::time_point{}
        && now - last_interactive_pump_ < apart)
        return;
    last_interactive_pump_ = now;

    interactive_pump_depth_++;
    in_size_move_ = true;
    frame_state   = tick(scheduler, cmd_queue, false, nullptr, window_mgr, frame_state);
    in_size_move_ = false;
    interactive_pump_depth_--;
}
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
// How long until the display can show another frame of the window.  0 where
// presenting itself waits for that.
static double seconds_to_next_frame(const WindowContext& w)
{
    const AnimationTickGate& gate = w.ui_ctx->display_gate;
    if (w.swapchain.present_mode != VK_PRESENT_MODE_MAILBOX_KHR || !gate.active())
        return 0.0;
    return gate.wait_timeout_seconds(AnimationTickGate::Clock::now(), 0.1);
}

static void sleep_exactly(double seconds)
{
    [[maybe_unused]] const FineClock clock(static_cast<int>(std::ceil(seconds * 1000.0)));
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
}

void SessionRuntime::wait_for_display(WindowManager& windows)
{
    auto&                       vk = static_cast<VulkanBackend&>(backend_);
    std::vector<WindowContext*> next;
    // While a window is resized its next size would come after the image, which
    // is then taken in vain: the driver needs longer to replace such a swapchain.
    const auto resizing_since = std::chrono::steady_clock::now() - std::chrono::milliseconds(250);
    for (auto* w : windows.windows())
        if (w->ui_ctx && !w->should_close && !w->minimized && !w->needs_resize
            && w->resize_time < resizing_since && !w->awaiting_first_frame && !w->swapchain_dirty
            && !w->swapchain_invalidated && redraw_tracker_.will_redraw(w->id))
            next.push_back(w);

    // Until the first of them may be drawn, but not past the next frame of an
    // animation, which may be in a window on a faster display.
    using Clock        = AnimationTickGate::Clock;
    const auto& gate   = animation_tick_gate_;
    double      wait_s = next.empty() ? 0.0 : gate.wait_timeout_seconds(Clock::now(), 0.1);
    for (const auto* w : next)
        wait_s = std::min(wait_s, seconds_to_next_frame(*w));
    if (wait_s > 0.0)
        sleep_exactly(wait_s);

    const double frame_wait_s = static_cast<double>(VulkanBackend::FRAME_WAIT_NS) * 1e-9;
    const double most_s       = gate.wait_timeout_seconds(Clock::now(), frame_wait_s);
    const auto   most         = static_cast<uint64_t>(1e9 * most_s);
    if (next.size() == 1)
    {
        vk.acquire_frame(*next.front(), most);
        return;
    }
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::nanoseconds(most);
    while (!next.empty() && std::chrono::steady_clock::now() < give_up)
    {
        bool busy = true;
        for (auto* w : next)
            busy = vk.acquire_frame(*w, 0) == VulkanBackend::FrameAcquire::Busy && busy;
        if (!busy)
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
#endif

void SessionRuntime::queue_detach(PendingDetach pd)
{
    pending_detaches_.push_back(std::move(pd));
}

void SessionRuntime::queue_move(PendingMove pm)
{
    pending_moves_.push_back(pm);
}

FrameState SessionRuntime::tick(FrameScheduler&  scheduler,
                                CommandQueue&    cmd_queue,
                                bool             headless,
                                WindowUIContext* headless_ui_ctx,
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                                WindowManager* window_mgr,
#endif
                                FrameState& frame_state)
{
    newly_created_window_ids_.clear();
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // Called from within the event handling of another tick, while Windows has the
    // event loop: draws, and leaves the windows and the events to that one.
    const bool in_size_move = in_size_move_;
#else
    constexpr bool in_size_move = false;
#endif
    FrameProfiler& profiler = in_size_move ? size_move_profiler_ : profiler_;

    const bool vsync_mode              = scheduler.mode() == FrameScheduler::Mode::VSync;
    bool       scheduled_animation     = false;
    bool       animation_due_tick      = false;
    bool       allow_animation_tick    = true;
    bool       should_render_tick      = true;   // Any window
    bool       caret_drawn             = false;
    bool       drawn                   = false;   // Any window
    bool       has_any_animation       = false;
    bool       has_ui_chrome_animation = false;
    float      max_animation_fps       = 0.0f;
    float      animation_dt            = 0.0f;

    profiler.begin_frame();

    try
    {
        scheduler.begin_frame();
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_CRITICAL("main_loop", "Frame scheduler failed: " + std::string(e.what()));
        running_ = false;
        return frame_state;
    }

    // Drain command queue (apply app-thread mutations)
    SPECTRA_PROFILE_BEGIN(profiler, "cmd_drain");
    size_t commands_processed = cmd_queue.drain();
    SPECTRA_PROFILE_END(profiler, "cmd_drain");
    if (commands_processed > 0)
    {
        redraw_tracker_.mark_dirty("commands");
        SPECTRA_LOG_TRACE("main_loop",
                          "Processed " + std::to_string(commands_processed) + " commands");
    }

    // Drain deferred events from background threads.
    if (event_system_)
        event_system_->drain_all_deferred();

    // Commit pending thread-safe series data from background threads.
    SPECTRA_PROFILE_BEGIN(profiler, "series_commit");
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    commit_thread_safe_series(open_window_contexts(window_mgr), window_mgr);
#else
    commit_thread_safe_series({}, nullptr);
#endif
    SPECTRA_PROFILE_END(profiler, "series_commit");

    scheduled_animation = vsync_mode && animation_tick_gate_.active();
    if (scheduled_animation)
        animation_tick_gate_.accumulate_dt(scheduler.dt());

    const auto frame_now = AnimationTickGate::Clock::now();
    animation_due_tick   = scheduled_animation && animation_tick_gate_.should_tick(frame_now);
    allow_animation_tick = (not vsync_mode) || (not scheduled_animation) || animation_due_tick;
    if (caret_window_ != 0 && std::chrono::steady_clock::now() >= next_caret_frame_)
        redraw_tracker_.draw_once(caret_window_);
    should_render_tick = headless || (not redraw_tracker_.is_idle()) || animation_due_tick;

    animation_dt = scheduler.dt();
    if (vsync_mode && scheduled_animation)
        animation_dt = animation_due_tick ? animation_tick_gate_.consume_accumulated_dt() : 0.0f;

        // ── Unified window update + render loop ───────────────────────
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (window_mgr)
    {
        auto* vk = static_cast<VulkanBackend*>(&backend_);

        // Advance the deferred-deletion frame counter once per tick
        // (not per window) so buffers survive the correct number of frames.
        vk->advance_deferred_deletion();

        std::vector<WindowContext*> not_drawn;

        // Of the figures a window shows, 0 without an animation.  Panes count too:
        // the active tab need not be the animated one.
        const auto animation_rate = [&](WindowContext& w)
        {
            float      rate = 0.0f;
            const auto add  = [&](const Figure* f)
            {
                if (f && f->has_animation())
                    rate =
                        std::max(rate,
                                 f->anim_.fps > 0.0f ? f->anim_.fps : window_mgr->refresh_rate(w));
            };
            const Figure* active = registry_.get(w.active_figure_id);
            add(active);
            if (active && w.ui_ctx && w.ui_ctx->dock_system.is_split())
                for (const auto& pinfo : w.ui_ctx->dock_system.get_pane_infos())
                    add(registry_.get(pinfo.figure_index));
            return rate;
        };

        // A window whose display still holds all of its images waits, while the
        // others are drawn.  A display that is late for one would otherwise cost
        // the animations in all of them a frame: 120 fps became 96.
        const auto waits_for_display = [&](WindowContext& w)
        {
            const bool others = std::any_of(
                window_mgr->windows().begin(),
                window_mgr->windows().end(),
                [&](WindowContext* o) {
                    return o != &w
                           && (redraw_tracker_.needs_redraw(o->id) || animation_rate(*o) > 0.0f);
                });
            // A drag must not wait either: Windows moves the window in between.
            const bool   may_wait = !others && !in_size_move;
            const double wait_s   = w.awaiting_first_frame ? 0.0 : seconds_to_next_frame(w);
            if (wait_s > 0.0 && may_wait)
                sleep_exactly(wait_s);
            else if (wait_s > 0.0)
            {
                redraw_tracker_.put_off(w.id);
                return true;
            }
            if (may_wait || w.awaiting_first_frame || w.ui_ctx->needs_resize || w.swapchain_dirty
                || w.swapchain_invalidated
                || vk->acquire_frame(w, 0) != VulkanBackend::FrameAcquire::Busy)
                return false;
            redraw_tracker_.put_off(w.id);
            return true;
        };

        for (auto* wctx : window_mgr->windows())
        {
            // Device lost is unrecoverable: stop rendering the remaining
            // windows; the check at the end of tick() shuts the session down.
            if (vk->is_device_lost())
                break;

            if (wctx->should_close)
                continue;

            // Skip windows created this frame
            if (std::find(newly_created_window_ids_.begin(),
                          newly_created_window_ids_.end(),
                          wctx->id)
                != newly_created_window_ids_.end())
                continue;

            // Handle minimized window (0x0 framebuffer): skip until restored
            uint32_t fb_w = 0;
            uint32_t fb_h = 0;
            if (!vk->query_window_framebuffer_size(*wctx, fb_w, fb_h))
                continue;

            if (!wctx->ui_ctx)
            {
                window_mgr->show_new_window(*wctx);
                continue;
            }

            if (wctx->awaiting_first_frame)
                redraw_tracker_.mark_dirty("first frame", wctx->id);

            // A minimised window goes on (its on_frame may collect data) but is
            // not drawn: Windows cannot present to it, and trying again and
            // again kept a CPU core busy.  A capture still gets its frame.
            const bool minimized = window_mgr->is_minimized(*wctx);
            if (wctx->minimized && !minimized)
                redraw_tracker_.mark_dirty("restored", wctx->id);
            wctx->minimized = minimized;

            // OS title follows the active figure ("<figure> — Spectra").
            window_mgr->sync_window_title(*wctx);

            // Set active window for Vulkan operations
            vk->set_active_window(wctx);

            // Switch to this window's ImGui context
            if (wctx->imgui_context)
                ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));

            // Sync WindowContext resize state → UIContext resize fields
            if (wctx->needs_resize)
            {
                redraw_tracker_.mark_dirty("resize", wctx->id);
                wctx->ui_ctx->needs_resize          = true;
                wctx->ui_ctx->new_width             = wctx->pending_width;
                wctx->ui_ctx->new_height            = wctx->pending_height;
                wctx->ui_ctx->resize_requested_time = wctx->resize_time;
                wctx->needs_resize                  = false;
            }

            // Catch resize drift between GLFW callbacks: if the live framebuffer
            // no longer matches the swapchain, queue recreation this frame.
            if (fb_w > 0 && fb_h > 0
                && (fb_w != wctx->swapchain.extent.width || fb_h != wctx->swapchain.extent.height))
            {
                redraw_tracker_.mark_dirty("resize", wctx->id);
                wctx->ui_ctx->needs_resize          = true;
                wctx->ui_ctx->new_width             = fb_w;
                wctx->ui_ctx->new_height            = fb_h;
                wctx->ui_ctx->resize_requested_time = std::chrono::steady_clock::now();
            }

            if (in_size_move && (wctx->is_preview || wctx->panel_draw_callback))
                continue;

            // Preview windows: render the preview card with actual figure data
            if (wctx->is_preview)
            {
                if (not should_render_tick || !window_mgr->preview_on_screen()
                    || waits_for_display(*wctx))
                    continue;

                if (wctx->ui_ctx && wctx->ui_ctx->imgui_ui)
                {
                    // Find the figure being dragged by checking all windows' drag controllers
                    Figure* dragged_fig = nullptr;
                    for (auto* w : window_mgr->windows())
                    {
                        if (w->is_preview || !w->ui_ctx || !w->ui_ctx->imgui_ui)
                            continue;
                        auto* tdc = w->ui_ctx->imgui_ui->tab_drag_controller();
                        if (tdc && tdc->is_active())
                        {
                            dragged_fig = registry_.get(tdc->dragged_figure());
                            break;
                        }
                    }

                    // The card has the shape of the window it stands for: another
                    // size than for the last drag.
                    if (wctx->ui_ctx->needs_resize || wctx->swapchain_dirty
                        || wctx->swapchain_invalidated)
                    {
                        wctx->swapchain_invalidated = false;
                        vk->clear_swapchain_dirty();
                        vk->recreate_swapchain(fb_w, fb_h);
                        wctx->ui_ctx->imgui_ui->on_swapchain_recreated(*vk);
                        wctx->ui_ctx->needs_resize = false;
                    }

                    wctx->ui_ctx->imgui_ui->new_frame();
                    wctx->ui_ctx->imgui_ui->build_preview_ui(wctx->title, dragged_fig);

                    bool frame_ok = vk->begin_frame();
                    if (frame_ok)
                    {
                        vk->begin_render_pass(Color{0.0f, 0.0f, 0.0f, 0.0f});
                        wctx->ui_ctx->imgui_ui->render(*vk);
                        vk->end_render_pass();
                        vk->end_frame();
                    }
                    else
                    {
                        ImGui::EndFrame();
                    }
                    wctx->ui_ctx->display_gate.schedule_next(AnimationTickGate::Clock::now(),
                                                             window_mgr->refresh_rate(*wctx));
                }
                continue;
            }

            // ── Panel window: lightweight ImGui frame with panel callback ──
            if (wctx->panel_draw_callback)
            {
                if (not should_render_tick)
                    continue;

                if (wctx->ui_ctx && wctx->ui_ctx->imgui_ui)
                {
                    wctx->ui_ctx->imgui_ui->new_frame();

                    ImGuiViewport* pvp = ImGui::GetMainViewport();

                    // ── Custom title bar ──
                    const float scale      = wctx->ui_ctx->imgui_ui->theme_mgr()
                                                 ? wctx->ui_ctx->imgui_ui->theme_mgr()->ui_scale()
                                                 : 1.0f;
                    const float kTitleBarH = 32.0f * scale;
                    const float kBtnSize   = 28.0f * scale;
                    const float kCornerR   = 8.0f * scale;
                    const float kBorderW   = scale;

                    // Theme-aware chrome so panel windows match the active theme.
                    const ui::ThemeColors& th              = ui::theme();
                    const ImU32            col_title_bg    = ui::to_imu32(th.bg_secondary, 1.0f);
                    const ImU32            col_title_text  = ui::to_imu32(th.text_primary);
                    const ImU32            col_close_hover = ui::to_imu32(th.error, 0.80f);
                    const ImU32            col_close_icon  = ui::to_imu32(th.text_secondary);
                    const ImU32            col_border      = ui::to_imu32(th.border_subtle);
                    const ImU32            col_body_bg     = ui::to_imu32(th.bg_primary, 1.0f);

                    ImVec2 wp = pvp->WorkPos;
                    ImVec2 ws = pvp->WorkSize;

                    // Draw full-window background with rounded top corners
                    ImDrawList* bg_dl = ImGui::GetBackgroundDrawList();
                    bg_dl->AddRectFilled(wp,
                                         ImVec2(wp.x + ws.x, wp.y + ws.y),
                                         col_body_bg,
                                         kCornerR,
                                         ImDrawFlags_RoundCornersTop);

                    // Title bar background
                    ImVec2 tb_min = wp;
                    ImVec2 tb_max = ImVec2(wp.x + ws.x, wp.y + kTitleBarH);
                    bg_dl->AddRectFilled(tb_min,
                                         tb_max,
                                         col_title_bg,
                                         kCornerR,
                                         ImDrawFlags_RoundCornersTop);

                    // Subtle bottom border on title bar
                    bg_dl->AddLine(ImVec2(tb_min.x, tb_max.y),
                                   ImVec2(tb_max.x, tb_max.y),
                                   col_border,
                                   kBorderW);

                    // Title text (centered vertically in title bar)
                    {
                        const char* title_str = wctx->title.c_str();
                        ImVec2      text_size = ImGui::CalcTextSize(title_str);
                        float       text_x    = wp.x + 12.0f * scale;
                        float       text_y    = wp.y + (kTitleBarH - text_size.y) * 0.5f;
                        bg_dl->AddText(ImVec2(text_x, text_y), col_title_text, title_str);
                    }

                    // ── Close button ──
                    float  close_x   = wp.x + ws.x - kBtnSize - 4.0f * scale;
                    float  close_y   = wp.y + (kTitleBarH - kBtnSize) * 0.5f;
                    ImVec2 close_min = ImVec2(close_x, close_y);
                    ImVec2 close_max = ImVec2(close_x + kBtnSize, close_y + kBtnSize);

                    ImVec2 mouse_pos = ImGui::GetMousePos();
                    bool   close_hovered =
                        (mouse_pos.x >= close_min.x && mouse_pos.x <= close_max.x
                         && mouse_pos.y >= close_min.y && mouse_pos.y <= close_max.y);

                    if (close_hovered)
                    {
                        bg_dl->AddRectFilled(close_min, close_max, col_close_hover, 6.0f * scale);
                    }

                    // Draw X icon
                    {
                        float cx   = close_x + kBtnSize * 0.5f;
                        float cy   = close_y + kBtnSize * 0.5f;
                        float half = 5.0f * scale;
                        ImU32 x_col =
                            close_hovered ? ui::to_imu32(th.text_inverse) : col_close_icon;
                        bg_dl->AddLine(ImVec2(cx - half, cy - half),
                                       ImVec2(cx + half, cy + half),
                                       x_col,
                                       1.5f * scale);
                        bg_dl->AddLine(ImVec2(cx + half, cy - half),
                                       ImVec2(cx - half, cy + half),
                                       x_col,
                                       1.5f * scale);
                    }

                    // Handle close click — route through WindowManager::request_close
                    // so process_pending_closes() destroys the OS window cleanly.
                    if (close_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    {
                        window_mgr->request_close(wctx->id);
                    }

                    // ── Title bar drag to move ──
                    bool title_hovered =
                        (mouse_pos.x >= tb_min.x && mouse_pos.x <= tb_max.x
                         && mouse_pos.y >= tb_min.y && mouse_pos.y <= tb_max.y && !close_hovered);

    #ifdef SPECTRA_USE_GLFW
                    auto* glfw_win = static_cast<GLFWwindow*>(wctx->glfw_window);
    #endif
                    if (title_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    {
                        wctx->titlebar_dragging = true;
    #ifdef SPECTRA_USE_GLFW
                        double cx_d = NAN;
                        double cy_d = NAN;
                        glfwGetCursorPos(glfw_win, &cx_d, &cy_d);
                        wctx->drag_offset_x = cx_d;
                        wctx->drag_offset_y = cy_d;
    #elif defined(SPECTRA_USE_SDL3)
                        float cx_f, cy_f;
                        SDL_GetMouseState(&cx_f, &cy_f);
                        wctx->drag_offset_x = static_cast<double>(cx_f);
                        wctx->drag_offset_y = static_cast<double>(cy_f);
    #endif
                    }
                    if (wctx->titlebar_dragging)
                    {
                        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                        {
    #ifdef SPECTRA_USE_GLFW
                            double sx = NAN;
                            double sy = NAN;
                            glfwGetCursorPos(glfw_win, &sx, &sy);
                            int wx = 0;
                            int wy = 0;
                            glfwGetWindowPos(glfw_win, &wx, &wy);
                            int new_x = wx + static_cast<int>(sx - wctx->drag_offset_x);
                            int new_y = wy + static_cast<int>(sy - wctx->drag_offset_y);
                            glfwSetWindowPos(glfw_win, new_x, new_y);
    #elif defined(SPECTRA_USE_SDL3)
                            float sx, sy;
                            SDL_GetMouseState(&sx, &sy);
                            int wx = 0, wy = 0;
                            SDL_GetWindowPosition(static_cast<SDL_Window*>(wctx->glfw_window),
                                                  &wx,
                                                  &wy);
                            int new_x = wx + static_cast<int>(sx - wctx->drag_offset_x);
                            int new_y = wy + static_cast<int>(sy - wctx->drag_offset_y);
                            SDL_SetWindowPosition(static_cast<SDL_Window*>(wctx->glfw_window),
                                                  new_x,
                                                  new_y);
    #endif
                        }
                        else
                        {
                            wctx->titlebar_dragging = false;
                        }
                    }

                    // ── Panel content area (below title bar) ──
                    ImVec2 content_pos  = ImVec2(wp.x, wp.y + kTitleBarH);
                    ImVec2 content_size = ImVec2(ws.x, ws.y - kTitleBarH);
                    ImGui::SetNextWindowPos(content_pos);
                    ImGui::SetNextWindowSize(content_size);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                        ImVec2(8.0f * scale, 8.0f * scale));

                    ImGuiWindowFlags panel_flags =
                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
                        | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                        | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings
                        | ImGuiWindowFlags_NoDocking;

                    if (ImGui::Begin("##PanelContent", nullptr, panel_flags))
                        wctx->panel_draw_callback();
                    ImGui::End();
                    ImGui::PopStyleVar(3);

                    bool frame_ok = vk->begin_frame();
                    if (frame_ok)
                    {
                        vk->begin_render_pass(Color{0.0f, 0.0f, 0.0f, 1.0f});
                        wctx->ui_ctx->imgui_ui->render(*vk);
                        vk->end_render_pass();
                        vk->end_frame();
                    }
                    else
                    {
                        ImGui::EndFrame();
                    }
                }
                continue;
            }

            // Build per-window FrameState
            FrameState win_fs;
            win_fs.active_figure_id = wctx->active_figure_id;
            win_fs.active_figure    = registry_.get(win_fs.active_figure_id);
            // active_figure may be null (empty-start mode) — still render
            // ImGui chrome (menu bar, empty canvas) so the window isn't black.
            const float window_animation_fps = animation_rate(*wctx);
            win_fs.has_animation             = window_animation_fps > 0.0f;
            has_any_animation                = has_any_animation || win_fs.has_animation;
            max_animation_fps                = std::max(max_animation_fps, window_animation_fps);

    #if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
            // Mark dirty when the input handler is actively dragging (pan/zoom/box)
            // or when a zoom/inertia animation is still running.
            if (wctx->ui_ctx)
            {
                auto& ih = wctx->ui_ctx->input_handler;
                if (ih.mode() == InteractionMode::Dragging)
                    redraw_tracker_.mark_dirty("drag", wctx->id);
                if (ih.has_active_animations())
                    redraw_tracker_.mark_dirty("input_anim", wctx->id);
            }
    #endif

            // With vsync the gate says when, once the first frame has started it.
            if (win_fs.has_animation && (not vsync_mode || not animation_tick_gate_.active()))
                redraw_tracker_.mark_dirty("animation", wctx->id);

            // Runs whether or not this window renders this tick.
            if (wctx->ui_ctx && WindowRuntime::background_tick(*wctx->ui_ctx, win_fs.active_figure))
                redraw_tracker_.mark_dirty("live data", wctx->id);
            if (wctx->ui_ctx && wctx->ui_ctx->topics_panel.take_redraw())
                redraw_tracker_.mark_dirty("topics panel", wctx->id);

    #ifdef SPECTRA_USE_IMGUI
            if (wctx->ui_ctx && wctx->ui_ctx->imgui_ui
                && (wctx->ui_ctx->imgui_ui->has_active_chrome_animations(false)
                    || wctx->ui_ctx->imgui_ui->timeline_needs_frames(win_fs.has_animation)))
            {
                has_ui_chrome_animation = true;
                redraw_tracker_.mark_dirty("ui_chrome_anim", wctx->id);
            }
    #endif
            // Only the windows that changed: moving the pointer over one, or an
            // animation in it, does not draw the others again.
            if (!redraw_tracker_.needs_redraw(wctx->id)
                && !(animation_due_tick && win_fs.has_animation))
            {
                not_drawn.push_back(wctx);
                continue;
            }
            if (!minimized && waits_for_display(*wctx))
            {
                wctx->ui_ctx->waited_dt += scheduler.dt();
                if (allow_animation_tick)
                    wctx->ui_ctx->waited_animation_dt += animation_dt;
                continue;
            }
            should_render_tick = true;
            caret_drawn        = caret_drawn || wctx->id == caret_window_;

            {
                SPECTRA_PROFILE_SCOPE(profiler, "win_update");
                const float waited = std::exchange(wctx->ui_ctx->waited_animation_dt, 0.0f);
                win_rt_.update(*wctx->ui_ctx,
                               win_fs,
                               scheduler,
                               allow_animation_tick || waited > 0.0f,
                               (allow_animation_tick ? animation_dt : 0.0f) + waited,
                               &profiler,
                               window_mgr);
            }

            // Sync WindowContext::assigned_figures with FigureManager.
            // process_pending() (called inside update) may create, close, or
            // duplicate figures — keep assigned_figures in lockstep so that
            // detach/move operations can find the figure's owning window.
            if (wctx->ui_ctx->fig_mgr)
            {
                wctx->assigned_figures = wctx->ui_ctx->fig_mgr->figure_ids();
            }

            window_mgr->show_new_window(*wctx);

            bool rendered = false;
            if (wctx->minimized && !vk->has_pending_capture() && !vk->needs_window_copy(*wctx))
            {
                if (win_fs.imgui_frame_started)
                    ImGui::EndFrame();
                win_fs.imgui_frame_started = false;
                rendered                   = true;
            }
            else
            {
                SPECTRA_PROFILE_SCOPE(profiler, "win_render");
                rendered = win_rt_.render(*wctx->ui_ctx, win_fs, &profiler);
            }
            wctx->ui_ctx->display_gate.schedule_next(AnimationTickGate::Clock::now(),
                                                     window_mgr->refresh_rate(*wctx));
            if (!rendered)
            {
                redraw_tracker_.mark_dirty("swapchain_recovery", wctx->id);
            }
            drawn                       = drawn || rendered;
            wctx->ui_ctx->drawn_content = shown_content(*wctx, registry_);

            // The next window is drawn without waiting for the GPU.  The windows
            // share the Renderer's buffers, pipelines and textures; the backend
            // never overwrites or frees one that a submitted frame still uses.

            // Sync active figure back to WindowContext so the next frame
            // reads the correct figure (tab switch via FigureManager updates
            // win_fs.active_figure_id but nothing wrote it back to wctx).
            wctx->active_figure_id = win_fs.active_figure_id;

            // Keep per-window active figure in sync for command lambdas
            // (clipboard, view commands registered via register_standard_commands).
            wctx->ui_ctx->per_window_active_figure    = win_fs.active_figure;
            wctx->ui_ctx->per_window_active_figure_id = win_fs.active_figure_id;

            // Let the Topics panel know which figure the "Plot" button targets.
            wctx->ui_ctx->topics_panel.set_target_figure_id(win_fs.active_figure_id);

            // Sync back to the app-level frame_state for the initial window
            if (wctx == window_mgr->windows()[0])
            {
                frame_state = win_fs;
            }
        }

        // What a drawn window's callbacks and tools changed in another window.
        if (should_render_tick)
            for (auto* wctx : not_drawn)
                if (wctx->ui_ctx->drawn_content != shown_content(*wctx, registry_))
                    redraw_tracker_.mark_dirty("changed from outside", wctx->id);
    }
#endif

    // Headless path (no GLFW, no WindowManager)
    if (headless && headless_ui_ctx && should_render_tick)
    {
        win_rt_.update(*headless_ui_ctx,
                       frame_state,
                       scheduler,
                       allow_animation_tick,
                       animation_dt,
                       &profiler
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                       ,
                       nullptr
#endif
        );
        drawn = win_rt_.render(*headless_ui_ctx, frame_state, &profiler);
    }

    // Simple render path for non-Vulkan backends (e.g. WebGPU) that don't
    // use WindowManager.  No ImGui, no multi-window — just render the
    // active figure directly.  Always render (no smart redraw tracking
    // without WindowManager to drive the dirty state).
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (!headless && !window_mgr && frame_state.active_figure)
    {
        // Lay the figure out in logical pixels; the backend's pixel scale
        // (devicePixelRatio in the browser) maps them onto the framebuffer,
        // so text and line widths keep their size and stay sharp on HiDPI.
        auto*          fig      = frame_state.active_figure;
        const float    ps       = backend_.pixel_scale();
        const uint32_t layout_w = logical_extent(backend_.swapchain_width(), ps);
        const uint32_t layout_h = logical_extent(backend_.swapchain_height(), ps);
        fig->config_.width      = layout_w;
        fig->config_.height     = layout_h;
        fig->compute_layout();

        if (backend_.begin_frame())
        {
            renderer_.begin_render_pass();
            renderer_.set_legend_overlay_active(false);   // no ImGui overlay here
            renderer_.render_figure_content(*fig);
            renderer_.render_text(static_cast<float>(layout_w), static_cast<float>(layout_h));
            renderer_.end_render_pass();
            backend_.end_frame();
            drawn = true;
        }
    }
#endif
    drawn_frames_ += drawn ? 1 : 0;
    // An animation has changed the figures since, not the program between two steps.
    if (drawn)
        shown_at_rest_.reset();

        // ── Process deferred preview window create/destroy ─────────
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (window_mgr && !in_size_move)
    {
        window_mgr->process_deferred_preview();
    }
#endif

    // ── Process deferred detach requests ─────────────────────────
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (window_mgr && !in_size_move && !pending_detaches_.empty())
    {
        for (auto& pd : pending_detaches_)
        {
            // Find the window that actually owns this figure
            WindowContext* src_wctx = nullptr;
            for (auto* w : window_mgr->windows())
            {
                if (!w)
                    continue;
                for (auto fid : w->assigned_figures)
                {
                    if (fid == pd.figure_id)
                    {
                        src_wctx = w;
                        break;
                    }
                }
                if (src_wctx)
                    break;
            }
            if (!src_wctx || !src_wctx->ui_ctx || !src_wctx->ui_ctx->fig_mgr)
                continue;
            auto* src_fm = src_wctx->ui_ctx->fig_mgr;

            // The only tab takes its window along, with its size and panels.
            if (src_wctx->assigned_figures.size() == 1 && pd.more.empty() && pd.file.empty()
                && !pd.restored)
            {
                window_mgr->place_window(*src_wctx, pd.screen_x, pd.screen_y);
                continue;
            }

            Figure*     moved_figure = registry_.get(pd.figure_id);
            MovedFigure moved = begin_figure_move(*src_wctx->ui_ctx, pd.figure_id, moved_figure);
            FigureState detached_state = src_fm->remove_figure(pd.figure_id);

            const auto [width, height] = window_mgr->new_window_size(moved_figure, src_wctx);

            auto& pf = src_wctx->assigned_figures;
            pf.erase(std::remove(pf.begin(), pf.end(), pd.figure_id), pf.end());
            if (src_wctx->active_figure_id == pd.figure_id)
                src_wctx->active_figure_id = src_fm->active_index();

            if (pf.empty())
                window_mgr->retire_window(*src_wctx);

            auto* new_wctx = window_mgr->detach_figure(pd.figure_id,
                                                       width,
                                                       height,
                                                       pd.title,
                                                       pd.screen_x,
                                                       pd.screen_y);

            if (new_wctx && new_wctx->ui_ctx && new_wctx->ui_ctx->fig_mgr)
            {
                auto* new_fm                = new_wctx->ui_ctx->fig_mgr;
                new_fm->state(pd.figure_id) = std::move(detached_state);
                std::string correct_title   = new_fm->get_title(pd.figure_id);
                if (new_fm->tab_bar())
                    new_fm->tab_bar()->set_tab_title(0, correct_title);
            }
            finish_figure_move(src_wctx->ui_ctx.get(),
                               new_wctx ? new_wctx->ui_ctx.get() : nullptr,
                               pd.figure_id,
                               moved_figure,
                               std::move(moved));
            if (new_wctx)
            {
                for (const FigureId id : pd.more)
                    window_mgr->move_figure(id, src_wctx->id, new_wctx->id);
                if (new_wctx->ui_ctx && (!pd.file.empty() || pd.restored))
                {
                    if (!pd.more.empty() && new_wctx->ui_ctx->fig_mgr)
                        new_wctx->ui_ctx->fig_mgr->switch_to(pd.figure_id);
                    DocumentSession& document = new_wctx->ui_ctx->document;
                    if (pd.restored)
                        document.adopt_restored(pd.file, pd.file_stamp, pd.autosave);
                    else
                        document.adopt_file(pd.file, pd.file_stamp);
                    // Its figures can take more from the data files listed here.
                    if (src_wctx->ui_ctx)
                        new_wctx->ui_ctx->data_sidebar.add_unloaded_files(
                            src_wctx->ui_ctx->data_sidebar.files());
                }
                if (src_wctx->assigned_figures.empty() && !src_wctx->should_close)
                    window_mgr->retire_window(*src_wctx);
            }

            frame_state.active_figure_id = src_fm->active_index();
            frame_state.active_figure    = registry_.get(frame_state.active_figure_id);

            if (new_wctx)
                newly_created_window_ids_.push_back(new_wctx->id);
        }
        pending_detaches_.clear();
    }

    // ── Process deferred cross-window moves ──────────────────────
    if (window_mgr && !in_size_move && !pending_moves_.empty())
    {
        for (auto& pm : pending_moves_)
        {
            SPECTRA_LOG_DEBUG("window_manager",
                              "Processing cross-window move: fig=" + std::to_string(pm.figure_id)
                                  + " target_wid=" + std::to_string(pm.target_window_id)
                                  + " drop_zone=" + std::to_string(pm.drop_zone));

            // Find source window (the one that has this figure)
            WindowContext* src_wctx = nullptr;
            WindowContext* dst_wctx = nullptr;
            for (auto* w : window_mgr->windows())
            {
                if (!w)
                    continue;
                if (w->id == pm.target_window_id)
                    dst_wctx = w;
                for (auto fid : w->assigned_figures)
                {
                    if (fid == pm.figure_id)
                        src_wctx = w;
                }
            }

            if (!src_wctx || !dst_wctx || src_wctx == dst_wctx)
            {
                SPECTRA_LOG_DEBUG("window_manager",
                                  "Skipping cross-window move: fig=" + std::to_string(pm.figure_id)
                                      + " src_valid=" + std::to_string(src_wctx != nullptr)
                                      + " dst_valid=" + std::to_string(dst_wctx != nullptr)
                                      + " same_window=" + std::to_string(src_wctx == dst_wctx));
                continue;
            }
            if (!src_wctx->ui_ctx || !src_wctx->ui_ctx->fig_mgr)
                continue;
            if (!dst_wctx->ui_ctx || !dst_wctx->ui_ctx->fig_mgr)
                continue;

            auto* src_fm = src_wctx->ui_ctx->fig_mgr;
            auto* dst_fm = dst_wctx->ui_ctx->fig_mgr;

            // Remove from source
            Figure*     moved_figure = registry_.get(pm.figure_id);
            MovedFigure moved = begin_figure_move(*src_wctx->ui_ctx, pm.figure_id, moved_figure);
            FigureState moved_state = src_fm->remove_figure(pm.figure_id);

            auto& spf = src_wctx->assigned_figures;
            spf.erase(std::remove(spf.begin(), spf.end(), pm.figure_id), spf.end());
            if (src_wctx->active_figure_id == pm.figure_id)
                src_wctx->active_figure_id = src_fm->active_index();

            if (spf.empty())
                window_mgr->retire_window(*src_wctx);

            // Add figure to the dock system so it appears in split views.
            // IMPORTANT: save the dock active figure BEFORE add_figure(),
            // because add_figure → switch_to → tab bar callback will change
            // active_figure_index to the new figure (which isn't in any pane
            // yet), making active_pane() return nullptr.
            auto&    dst_dock         = dst_wctx->ui_ctx->dock_system;
            FigureId prev_dock_active = dst_dock.active_figure_index();

            // Add to destination
            dst_fm->add_figure(pm.figure_id, std::move(moved_state));
            dst_fm->queue_switch(pm.figure_id);
            dst_wctx->assigned_figures.push_back(pm.figure_id);
            dst_wctx->active_figure_id = pm.figure_id;
            finish_figure_move(src_wctx->ui_ctx.get(),
                               dst_wctx->ui_ctx.get(),
                               pm.figure_id,
                               moved_figure,
                               std::move(moved));

            // drop_zone: 0=None/Center(add tab), 1=Left, 2=Right, 3=Top, 4=Bottom, 5=Center
            // Use the figure in the pane the cursor was actually over (target_figure_id)
            // rather than the dock's globally active figure (prev_dock_active).
            // Fall back to prev_dock_active if target_figure_id wasn't set.
            FigureId anchor_fig =
                (pm.target_figure_id != INVALID_FIGURE_ID) ? pm.target_figure_id : prev_dock_active;

            bool did_split = false;
            if (pm.drop_zone >= 1 && pm.drop_zone <= 4 && anchor_fig != INVALID_FIGURE_ID)
            {
                // Directional split: split the pane containing anchor_fig
                // and place the NEW figure (pm.figure_id) in the new pane.
                SplitPane* split_result = nullptr;
                switch (pm.drop_zone)
                {
                    case 1:   // Left — split horizontally, new figure goes left
                        split_result = dst_dock.split_figure_right(anchor_fig, pm.figure_id, 0.5f);
                        if (split_result && split_result->parent())
                        {
                            auto* parent = split_result->parent();
                            if (parent->first() && parent->second())
                                parent->first()->swap_contents(*parent->second());
                        }
                        break;
                    case 2:   // Right — split horizontally, new figure goes right
                        split_result = dst_dock.split_figure_right(anchor_fig, pm.figure_id, 0.5f);
                        break;
                    case 3:   // Top — split vertically, new figure goes top
                        split_result = dst_dock.split_figure_down(anchor_fig, pm.figure_id, 0.5f);
                        if (split_result && split_result->parent())
                        {
                            auto* parent = split_result->parent();
                            if (parent->first() && parent->second())
                                parent->first()->swap_contents(*parent->second());
                        }
                        break;
                    case 4:   // Bottom — split vertically, new figure goes bottom
                        split_result = dst_dock.split_figure_down(anchor_fig, pm.figure_id, 0.5f);
                        break;
                }
                if (split_result)
                {
                    did_split = true;
                    dst_dock.set_active_figure_index(pm.figure_id);
                }
            }

            if (!did_split)
            {
                // Center / None: add as a tab in the pane the cursor was over
                if (dst_dock.is_split())
                {
                    auto* target_pane = dst_dock.split_view().pane_for_figure(anchor_fig);
                    if (!target_pane)
                    {
                        auto all = dst_dock.split_view().all_panes();
                        if (!all.empty())
                            target_pane = all.front();
                    }
                    if (target_pane && target_pane->is_leaf())
                        target_pane->add_figure(pm.figure_id);
                    dst_dock.set_active_figure_index(pm.figure_id);
                }
            }

            SPECTRA_LOG_DEBUG("window_manager",
                              "Cross-window move complete: fig=" + std::to_string(pm.figure_id)
                                  + " " + std::to_string(src_wctx->id) + "->"
                                  + std::to_string(dst_wctx->id)
                                  + " src_figs=" + std::to_string(src_wctx->assigned_figures.size())
                                  + " dst_figs=" + std::to_string(dst_wctx->assigned_figures.size())
                                  + " split=" + std::to_string(dst_dock.is_split() ? 1 : 0));
        }
        pending_moves_.clear();
    }
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    // It takes about 0.1 s, in which no input is handled: not while there is
    // something to draw.  A tab that is dragged out before makes it itself.
    if (window_mgr && !in_size_move && redraw_tracker_.is_idle())
        window_mgr->warmup_preview_when_shown();
#endif

    // Only run the scheduler's sleep/spin-wait pacing when actively rendering.
    // When idle, glfwWaitEventsTimeout() handles pacing instead — the scheduler's
    // spin-wait would otherwise burn CPU to hit target FPS on frames that don't
    // need rendering (e.g. mouse hover wakeups).
    if (!in_size_move && !redraw_tracker_.is_idle())
        scheduler.end_frame();
    profiler.end_frame();

    if (vsync_mode)
    {
        if (should_render_tick)
        {
            if (not has_any_animation)
            {
                animation_tick_gate_.clear();
            }
            else if (allow_animation_tick)
            {
                float effective_fps =
                    max_animation_fps > 0.0f ? max_animation_fps : scheduler.target_fps();
                animation_tick_gate_.schedule_next(AnimationTickGate::Clock::now(), effective_fps);
            }
        }
    }
    else
    {
        animation_tick_gate_.clear();
    }

    // ── Poll events + check exit ─────────────────────────────────
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    if (window_mgr)
    {
        // Only check for sustained states that don't generate fresh OS events.
        // Mouse movement / scroll / clicks already wake glfwWaitEventsTimeout()
        // as OS cursor-pos / scroll / button events — checking io.MouseDelta or
        // io.MouseDown here would re-mark dirty every rendered frame and cause
        // a 100% CPU spin loop while the mouse is moving.
        // Aggregate across ALL open windows so an active text input or drag in
        // window 1 isn't masked when window 2 happens to be last in the loop.
        ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
        uint64_t      shown    = 1469598103934665603ull;   // FNV-1a
        const auto    add      = [&shown](uint64_t v) { shown = (shown ^ v) * 1099511628211ull; };
        uint32_t      caret    = 0;
        for (auto* wctx : window_mgr->windows())
        {
            if (!wctx || wctx->should_close || !wctx->imgui_context)
                continue;
            add(wctx->id);
            add(wctx->active_figure_id);
            for (const FigureId id : wctx->assigned_figures)
                add(id);
            ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
            ImGuiIO& io = ImGui::GetIO();

            // Active ImGui widget sustained across frames (slider drag, text
            // selection).  A text field that waits for keys only blinks.
            if (io.WantTextInput && !ImGui::IsAnyMouseDown())
                caret = wctx->id;
            else if (ImGui::IsAnyItemActive() || io.WantTextInput)
                redraw_tracker_.mark_dirty("imgui_active", wctx->id);

            // A focus request (a dialog focusing its text field as it
            // appears) is applied in the next frame: render it now, not in
            // the frame of the next click, which it would swallow.
            if (ui::nav_request_pending(*ImGui::GetCurrentContext()) || ui::field_focus_pending())
                redraw_tracker_.mark_dirty("imgui_focus_request", wctx->id);

            // Nothing of a minimised window is drawn, so its panels wait too.
            if (!wctx->minimized && ui::platform_windows_need_frame())
                redraw_tracker_.mark_dirty("panel window", wctx->id);

            // Queued keyboard characters (typing in the command bar, etc.).
            if (io.InputQueueCharacters.Size > 0)
                redraw_tracker_.mark_dirty("keyboard", wctx->id);
        }
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        redraw_tracker_.note_shown(shown);
        if (caret_drawn || caret != caret_window_)
            next_caret_frame_ = std::chrono::steady_clock::now() + CARET_FRAME;
        caret_window_ = caret;

        if (in_size_move)
        {
            redraw_tracker_.end_frame();
            return frame_state;
        }

        SPECTRA_PROFILE_BEGIN(profiler, "poll_events");
        const bool keep_animating = has_any_animation || has_ui_chrome_animation;
        if (!keep_animating && redraw_tracker_.is_idle())
        {
            double wait_timeout_s = idle_wait_s_;
            if (vsync_mode && scheduled_animation)
            {
                wait_timeout_s =
                    animation_tick_gate_.wait_timeout_seconds(AnimationTickGate::Clock::now(),
                                                              idle_wait_s_);
            }
            if (caret_window_ != 0)
            {
                const std::chrono::duration<double> blink =
                    next_caret_frame_ - std::chrono::steady_clock::now();
                wait_timeout_s = std::clamp(blink.count(), 0.0, wait_timeout_s);
            }
            window_mgr->wait_events_timeout(wait_timeout_s);
        }
        else if (keep_animating && redraw_tracker_.is_idle())
        {
            // Wait with timeout so OS mouse/keyboard events wake immediately
            // instead of blocking inside sleep_for() for up to 100 ms.
            const double wait_s = vsync_mode ? animation_tick_gate_.wait_timeout_seconds(
                                                   AnimationTickGate::Clock::now(),
                                                   0.1)
                                             : 0.0;
            if (wait_s > 0.0)
                window_mgr->wait_events_timeout(wait_s);
            else
                window_mgr->poll_events();
        }
        else
        {
            // Then the input is as new as can be when the frame is drawn.
            wait_for_display(*window_mgr);
            window_mgr->poll_events();
        }
        SPECTRA_PROFILE_END(profiler, "poll_events");
        window_mgr->process_pending_closes();

        if (!window_mgr->any_window_open())
        {
            SPECTRA_LOG_INFO("main_loop", "All windows closed, exiting loop");
            running_ = false;
        }
    }
#endif

    // Headless without animation: single frame
    if (headless && frame_state.active_figure && !frame_state.has_animation)
    {
        SPECTRA_LOG_INFO("main_loop", "Headless single frame mode, exiting loop");
        running_ = false;
    }

    // Refresh active_figure pointer in case it was destroyed during process_pending_closes
    frame_state.active_figure = registry_.get(frame_state.active_figure_id);

    // Advance the redraw tracker — decrement grace counter.
    redraw_tracker_.end_frame();

    // Periodic resource utilization log (CPU%, RAM, frame timing).
    double frame_ms = static_cast<double>(scheduler.dt()) * 1000.0;
    resource_monitor_.tick(frame_ms);

    // begin_frame()/end_frame() report VK_ERROR_DEVICE_LOST by returning
    // instead of throwing.  The device cannot be recovered, so stop the loop
    // rather than skipping frames forever.
    if (running_ && backend_.is_device_lost())
    {
        SPECTRA_LOG_CRITICAL("main_loop", "GPU device lost, shutting down");
        running_ = false;
    }

    return frame_state;
}

#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))
void SessionRuntime::draw_program_changes(WindowManager* window_mgr)
{
    if (window_mgr && shown_at_rest_ && *shown_at_rest_ != shown_in_all(*window_mgr, registry_))
        redraw_tracker_.mark_dirty("program change");
    if (!redraw_tracker_.is_idle())
        shown_at_rest_.reset();
}

void SessionRuntime::remember_shown(WindowManager* window_mgr)
{
    if (!redraw_tracker_.is_idle())
        shown_at_rest_.reset();
    else if (window_mgr && !shown_at_rest_)
        shown_at_rest_ = shown_in_all(*window_mgr, registry_);
}
#else
void SessionRuntime::draw_program_changes(WindowManager*)
{
    redraw_tracker_.mark_dirty("program step");
}

void SessionRuntime::remember_shown(WindowManager*) {}
#endif

void SessionRuntime::commit_thread_safe_series(const std::vector<WindowUIContext*>& windows,
                                               [[maybe_unused]] WindowManager*      window_mgr)
{
    const std::vector<FigureId> ids        = registry_.all_ids();
    bool                        any_shared = false;
    for (auto id : ids)
    {
        if (Figure* fig = registry_.get(id))
            fig->for_each_axes(
                [&](const AxesBase* ab)
                {
                    for (const auto& s : ab->series())
                        any_shared = any_shared || (s && s->is_thread_safe());
                });
    }
    if (!any_shared)
        return;

#ifdef SPECTRA_USE_IMGUI
    // Samples that arrive are not the user's edit; edits made before are.
    for (WindowUIContext* w : windows)
        w->document.detect_changes();
#else
    (void)windows;
#endif

    std::vector<FigureId> committed;

    for (auto id : ids)
    {
        Figure* fig = registry_.get(id);
        if (!fig)
            continue;

        fig->for_each_axes(
            [&](AxesBase* ab)
            {
                bool axes_committed = false;
                for (auto& series_ptr : ab->series())
                {
                    if (!series_ptr->is_thread_safe())
                        continue;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
                    // Data appended while the window rests shows at once.
                    if (window_mgr && !series_ptr->has_wake_fn())
                        series_ptr->set_wake_fn(window_mgr->waker());
#endif
                    if (series_ptr->commit_pending())
                    {
                        axes_committed = true;
                        if (committed.empty() || committed.back() != id)
                            committed.push_back(id);
                    }
                }
                // Drive continuous topic-subscribed auto-zoom for 2D axes.
                // The flag is enabled by the Topics drag/drop subscribe path
                // and self-disables when the user pans or zooms.
                if (axes_committed)
                {
                    if (auto* ax2d = dynamic_cast<Axes*>(ab); ax2d && ax2d->topic_auto_zoom())
                        ax2d->topic_auto_zoom_tick();
                }
            });
    }

#ifdef SPECTRA_USE_IMGUI
    for (WindowUIContext* w : windows)
        w->document.absorb_external_changes();
#endif
    for (const FigureId id : committed)
    {
        bool in_window = false;
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (window_mgr)
            for (auto* w : window_mgr->windows())
                if (std::find(w->assigned_figures.begin(), w->assigned_figures.end(), id)
                    != w->assigned_figures.end())
                {
                    in_window = true;
    #ifdef SPECTRA_USE_IMGUI
                    // Nothing on screen changes for a tab that is behind another.
                    if (!shows_figure(*w, registry_, id))
                        continue;
    #endif
                    redraw_tracker_.mark_dirty("series_commit", w->id);
                }
#endif
        if (!in_window)
            redraw_tracker_.mark_dirty("series_commit");
    }
}

}   // namespace spectra
