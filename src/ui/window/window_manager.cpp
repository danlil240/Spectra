// WindowManager orchestration helpers kept alongside the split lifecycle,
// figure-op, and callback translation units.

#include "window_manager.hpp"

#include <cmath>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <string_view>
#include <utility>

#include "core/fine_clock.hpp"
#include "event_wait.hpp"
#include "platform/wayland_tab_drag.hpp"
#include "platform/x11_pointer.hpp"
#include "render/vulkan/window_context.hpp"
#include "ui/app/window_ui_context.hpp"
#include "window_pixels.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>

    #include "glfw_utils.hpp"
#endif

#ifdef SPECTRA_USE_SDL3
    #include <SDL3/SDL.h>
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/imgui/imgui_integration.hpp"
#endif

namespace spectra
{

void WindowManager::request_interactive_frame()
{
    if (!interactive_frame_handler_ || interactive_frame_in_flight_)
        return;
    interactive_frame_in_flight_ = true;
    interactive_frame_handler_();
    interactive_frame_in_flight_ = false;
}

void WindowManager::poll_events()
{
#ifdef SPECTRA_USE_GLFW
    glfwPollEvents();
#elif defined(SPECTRA_USE_SDL3)
    process_sdl3_events();
#endif
}

#ifdef SPECTRA_USE_IMGUI
void WindowManager::route_key(WindowUIContext& ui, int key, int action, int mods, double now)
{
    constexpr int RELEASE    = 0;
    constexpr int PRESS      = 1;
    constexpr int MOD_CTRL   = 0x0002;
    constexpr int KEY_ESC    = 256;
    constexpr int KEY_DELETE = 261;

    auto& input_handler = ui.input_handler;
    auto& imgui_ui      = ui.imgui_ui;
    auto& shortcut_mgr  = ui.shortcut_mgr;

    // While Settings is capturing a new keybinding, let ImGui see every key
    // without triggering live application commands.
    if (ui.settings_panel.is_capturing_shortcut())
        return;

    #ifndef __APPLE__   // there Alt is Option, which types
    if (ui.alt_tap.on_key(key, action, mods, now) && imgui_ui
        && !input_handler.is_any_drag_active())
        imgui_ui->on_alt_tapped();
    #else
    (void)now;
    #endif

    // A modal dialog (Settings, export, confirm prompts) owns the keyboard:
    // no shortcut may act on the plot behind it.  So does an open list or menu; a key
    // that was down before it opened is still released.
    if (imgui_ui && (imgui_ui->modal_open() || (imgui_ui->popup_open() && action != RELEASE)))
        return;
    // A panel got the keyboard with F6: Delete or G is not for the plot then.
    if (imgui_ui && action != RELEASE && imgui_ui->panel_has_keys()
        && !is_shortcut_in_panel(key, mods))
        return;

    // Never hijack text-editing keys (Delete, Ctrl+C/X/V/Z, etc.) while an
    // ImGui text input has focus: only the shortcuts that no text field uses, and
    // for that of the command palette only Escape.
    const bool want_text_input = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
    bool       is_app_shortcut = false;
    if (action == PRESS)
    {
        if (want_text_input)
            is_app_shortcut =
                key == KEY_ESC
                || (!ui.cmd_palette.is_open() && is_shortcut_in_text_field(key, mods));
        else
            is_app_shortcut = (mods & MOD_CTRL) != 0 || key == KEY_DELETE || key == KEY_ESC
                              || is_function_key(key);
    }
    if (imgui_ui && imgui_ui->panel_uses_key(key, mods))
        is_app_shortcut = false;
    if (is_app_shortcut && shortcut_mgr.on_key(key, action, mods))
        return;

    if (imgui_ui && imgui_ui->wants_capture_keyboard())
        return;
    if (shortcut_mgr.on_key(key, action, mods))
        return;
    input_handler.on_key(key, action, mods);
}
#endif

void WindowManager::wake_from_any_thread()
{
    // Both calls are documented as safe from any thread.
#ifdef SPECTRA_USE_GLFW
    glfwPostEmptyEvent();
#elif defined(SPECTRA_USE_SDL3)
    SDL_Event ev{};
    ev.type = SDL_EVENT_USER;
    SDL_PushEvent(&ev);
#endif
}

std::function<void()> WindowManager::waker() const
{
    return [gate = wake_gate_]()
    {
        // Held while posting: shutdown() waits, so the windowing library is
        // still there.
        std::lock_guard lock(gate->mutex);
        if (gate->open)
            wake_from_any_thread();
    };
}

void WindowManager::wait_events_timeout(double timeout_seconds)
{
    // An animation is due in some ms: on the coarse clock it came up to 15 ms late.
    [[maybe_unused]] const FineClock clock(static_cast<int>(std::ceil(timeout_seconds * 1000.0)));
#ifdef SPECTRA_USE_GLFW
    glfwWaitEventsTimeout(timeout_seconds);
#elif defined(SPECTRA_USE_SDL3)
    // Block until an event arrives or the timeout expires (like
    // glfwWaitEventsTimeout), then drain the queue.  SDL_WaitEventTimeout with
    // a null event leaves the event queued for process_sdl3_events().
    // Background threads wake this with SDL_PushEvent (see automation_server).
    if (timeout_seconds > 0.0)
        SDL_WaitEventTimeout(nullptr, sdl3_wait_timeout_ms(timeout_seconds));
    process_sdl3_events();
#else
    (void)timeout_seconds;
#endif
}

WindowContext* WindowManager::focused_window() const
{
    for (auto& wctx : windows_)
    {
        if (!wctx->should_close && wctx->is_focused)
            return wctx.get();
    }

    for (auto& wctx : windows_)
    {
        if (!wctx->should_close)
            return wctx.get();
    }

    return nullptr;
}

bool WindowManager::any_window_open() const
{
    for (auto& wctx : windows_)
    {
        if (!wctx->should_close)
            return true;
    }
    return false;
}

WindowContext* WindowManager::find_window(uint32_t window_id) const
{
    for (auto& wctx : windows_)
    {
        if (wctx->id == window_id)
            return wctx.get();
    }
    return nullptr;
}

WindowContext* WindowManager::find_window_for(const WindowUIContext* ui) const
{
    if (!ui)
        return nullptr;
    for (auto* wctx : active_ptrs_)
    {
        if (wctx && wctx->ui_ctx.get() == ui)
            return wctx;
    }
    return nullptr;
}

WindowUIContext* WindowManager::first_ui_context() const
{
    for (const auto* wctx : active_ptrs_)
    {
        if (wctx && wctx->ui_ctx && !wctx->should_close && !wctx->is_preview && !wctx->is_panel)
            return wctx->ui_ctx.get();
    }
    return nullptr;
}

bool WindowManager::close_window_with_last_figure(const WindowUIContext* ui)
{
    WindowContext* wctx = find_window_for(ui);
    if (!wctx)
        return false;
    bool other_figure_window = false;
    for (auto* other : active_ptrs_)
    {
        if (other && other != wctx && !other->is_preview && !other->is_panel && other->ui_ctx
            && !other->should_close)
            other_figure_window = true;
    }
    if (!other_figure_window)
        return false;
    request_close(wctx->id);
    return true;
}

void WindowManager::clear_figure_caches(Figure* fig)
{
#ifdef SPECTRA_USE_IMGUI
    if (!fig)
        return;

    for (auto* wctx : active_ptrs_)
    {
        if (!wctx || !wctx->ui_ctx)
            continue;
        wctx->ui_ctx->clear_figure_caches(fig);
    }
#else
    (void)fig;
#endif
}

void WindowManager::forget_nodes(Figure&                        fig,
                                 std::span<const Series* const> series,
                                 std::span<AxesBase* const>     axes,
                                 const WindowUIContext*         skip)
{
    for (auto* wctx : active_ptrs_)
        if (wctx && wctx->ui_ctx && wctx->ui_ctx.get() != skip)
            wctx->ui_ctx->forget_nodes(fig, series, axes);
}

void WindowManager::rebuild_active_list()
{
    active_ptrs_.clear();

    for (auto& wctx : windows_)
    {
        if (!wctx->should_close)
            active_ptrs_.push_back(wctx.get());
    }
}

bool WindowManager::is_minimized(const WindowContext& wctx) const
{
    if (!wctx.glfw_window)
        return false;
#ifdef SPECTRA_USE_GLFW
    auto* win = static_cast<GLFWwindow*>(wctx.glfw_window);
    int   w   = 0;
    int   h   = 0;
    glfwGetFramebufferSize(win, &w, &h);
    return nothing_visible(glfwGetWindowAttrib(win, GLFW_ICONIFIED) == GLFW_TRUE, w, h);
#elif defined(SPECTRA_USE_SDL3)
    auto* win = static_cast<SDL_Window*>(wctx.glfw_window);
    int   w   = 0;
    int   h   = 0;
    SDL_GetWindowSizeInPixels(win, &w, &h);
    return nothing_visible((SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) != 0, w, h);
#else
    return false;
#endif
}

float WindowManager::refresh_rate(WindowContext& wctx) const
{
    const auto now = std::chrono::steady_clock::now();
    if (wctx.refresh_rate > 0.0f && now - wctx.refresh_rate_at < std::chrono::seconds(1))
        return wctx.refresh_rate;
    float hz = 0.0f;
#ifdef SPECTRA_USE_GLFW
    if (auto* win = static_cast<GLFWwindow*>(wctx.glfw_window))
        if (GLFWmonitor* monitor = monitor_of_window(win))
            if (const GLFWvidmode* mode = glfwGetVideoMode(monitor))
                hz = whole_refresh_rate(mode->refreshRate);
#elif defined(SPECTRA_USE_SDL3)
    if (auto* win = static_cast<SDL_Window*>(wctx.glfw_window))
        if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win)))
            hz = mode->refresh_rate;
#endif
    wctx.refresh_rate    = hz >= 10.0f ? hz : 60.0f;
    wctx.refresh_rate_at = now;
    return wctx.refresh_rate;
}

bool WindowManager::dispatch_file_drop(uint32_t window_id, const char* path)
{
    if (!file_drop_handler_ || !path || path[0] == '\0')
        return false;
    file_drop_handler_(window_id, std::string(path));
    request_redraw("file_drop");
    return true;
}

#ifdef SPECTRA_USE_GLFW

void WindowManager::set_window_position(WindowContext& wctx, int x, int y)
{
    if (wctx.glfw_window)
        glfwSetWindowPos(static_cast<GLFWwindow*>(wctx.glfw_window), x, y);
}

bool WindowManager::is_mouse_button_held(int glfw_button) const
{
    if (mouse_release_tracking_ && glfw_button == GLFW_MOUSE_BUTTON_LEFT)
        return !mouse_release_seen_;

    for (auto& wctx : windows_)
    {
        if (wctx->glfw_window && !wctx->should_close)
        {
            if (glfwGetMouseButton(static_cast<GLFWwindow*>(wctx->glfw_window), glfw_button)
                == GLFW_PRESS)
                return true;
        }
    }
    return false;
}

bool WindowManager::get_global_cursor_pos(double&  screen_x,
                                          double&  screen_y,
                                          uint32_t reference_window_id) const
{
    WindowContext* wctx = nullptr;

    // Prefer the drag source window. During a tab tear-off, the button was
    // pressed on the source window, so on X11 it holds the implicit pointer
    // grab and glfwGetCursorPos() returns correct coordinates even when the
    // cursor is outside its bounds. The preview (tear-off) window must NOT be
    // used: it is floating and unfocused, never receives cursor-motion events,
    // and glfwGetCursorPos()/glfwGetWindowPos() on it return stale (0,0).
    if (reference_window_id != 0)
    {
        for (auto& w : windows_)
        {
            if (w->id == reference_window_id && w->glfw_window && !w->should_close)
            {
                wctx = w.get();
                break;
            }
        }
    }
    for (auto& w : windows_)
    {
        if (!wctx && w->glfw_window && !w->should_close && !w->is_preview && w->is_focused)
        {
            wctx = w.get();
            break;
        }
    }
    if (!wctx)
    {
        for (auto& w : windows_)
        {
            if (w->glfw_window && !w->should_close && !w->is_preview)
            {
                wctx = w.get();
                break;
            }
        }
    }
    if (!wctx)
        return false;

    auto*  glfw_win = static_cast<GLFWwindow*>(wctx->glfw_window);
    double cx       = 0.0;
    double cy       = 0.0;
    glfwGetCursorPos(glfw_win, &cx, &cy);
    int wx = 0;
    int wy = 0;
    glfwGetWindowPos(glfw_win, &wx, &wy);
    screen_x = wx + cx;
    screen_y = wy + cy;
    return true;
}

#else

void WindowManager::set_window_position(WindowContext& wctx, int x, int y)
{
    #ifdef SPECTRA_USE_SDL3
    if (wctx.glfw_window)
        SDL_SetWindowPosition(static_cast<SDL_Window*>(wctx.glfw_window), x, y);
    #else
    (void)wctx;
    (void)x;
    (void)y;
    #endif
}

bool WindowManager::is_mouse_button_held(int button) const
{
    #ifdef SPECTRA_USE_SDL3
    if (mouse_release_tracking_ && mouse_release_seen_)
        return false;
    const SDL_MouseButtonFlags mask = SDL_GetGlobalMouseState(nullptr, nullptr);
    return (mask & SDL_BUTTON_MASK(button)) != 0;
    #else
    (void)button;
    return false;
    #endif
}

bool WindowManager::get_global_cursor_pos(double&  screen_x,
                                          double&  screen_y,
                                          uint32_t reference_window_id) const
{
    #ifdef SPECTRA_USE_SDL3
    (void)reference_window_id;
    float gx = 0.0f;
    float gy = 0.0f;
    SDL_GetGlobalMouseState(&gx, &gy);
    screen_x = static_cast<double>(gx);
    screen_y = static_cast<double>(gy);
    return true;
    #else
    (void)screen_x;
    (void)screen_y;
    (void)reference_window_id;
    return false;
    #endif
}

#endif

void WindowManager::begin_mouse_release_tracking()
{
    mouse_release_tracking_ = true;
    mouse_release_seen_     = false;
    if (wayland_drag_)
        wayland_drag_->set_dragging(true);
}

void WindowManager::end_mouse_release_tracking()
{
    mouse_release_tracking_ = false;
    mouse_release_seen_     = false;
    if (wayland_drag_)
        wayland_drag_->set_dragging(false);
}

void WindowManager::on_drag_button_released()
{
    if (!mouse_release_tracking_)
        return;
    // GLFW reports a release of every held button when a window loses the
    // focus, whenever that is: another window opens, a notification takes it.
    // The window system knows whether the user let go.
    std::optional<bool> down;
    if (left_button_down_)
        down = left_button_down_();
    else if (wayland_drag_)
        down = wayland_drag_->left_button_down();
    else
        down = platform::x11_left_button_down();
    if (down.value_or(false))
        return;
    mouse_release_seen_ = true;
}

// ── Tab drags on native Wayland ─────────────────────────────────────────────

void WindowManager::connect_wayland_drag()
{
    if (!wayland_drag_)
        set_wayland_drag(platform::WaylandTabDrag::connect());
}

void WindowManager::set_wayland_drag(std::unique_ptr<platform::WaylandTabDrag> drag)
{
    wayland_drag_ = std::move(drag);
    if (!wayland_drag_)
        return;
    // GLFW is told of the release too, before or after: the drag counts this one.
    wayland_drag_->on_released = [this]
    {
        on_drag_button_released();
        request_redraw("tab_drag");
    };
}

bool WindowManager::drag_cursor_in(const WindowContext& wctx, double& x, double& y) const
{
#ifdef SPECTRA_USE_GLFW
    auto* window = static_cast<GLFWwindow*>(wctx.glfw_window);
    // GLFW has the last place the mouse had in each window, which on Wayland is
    // old for all but one.
    if (wayland_drag_)
    {
        if (wayland_drag_->cursor_in(window, x, y))
            return true;
        // Over none of our windows: how far from the one the drag began in.
        const bool in_another = std::any_of(
            windows_.begin(),
            windows_.end(),
            [&](const auto& w)
            {
                double wx = 0.0;
                double wy = 0.0;
                return wayland_drag_->cursor_in(static_cast<GLFWwindow*>(w->glfw_window), wx, wy);
            });
        return !in_another && wayland_drag_->cursor_from_pressed(window, x, y);
    }
    glfwGetCursorPos(window, &x, &y);
    return true;
#elif defined(SPECTRA_USE_SDL3)
    auto* window = static_cast<SDL_Window*>(wctx.glfw_window);
    float gx     = 0.0f;
    float gy     = 0.0f;
    SDL_GetGlobalMouseState(&gx, &gy);
    int wx = 0;
    int wy = 0;
    SDL_GetWindowPosition(window, &wx, &wy);
    x = static_cast<double>(gx - static_cast<float>(wx));
    y = static_cast<double>(gy - static_cast<float>(wy));
    return true;
#else
    (void)wctx;
    x = y = 0.0;
    return true;
#endif
}

// ── Window title / cascade placement ────────────────────────────────────────

void WindowManager::set_window_title(WindowContext& wctx, const std::string& title)
{
    if (wctx.title == title)
        return;
    wctx.title = title;
#ifdef SPECTRA_USE_GLFW
    if (wctx.glfw_window)
        glfwSetWindowTitle(static_cast<GLFWwindow*>(wctx.glfw_window), title.c_str());
#elif defined(SPECTRA_USE_SDL3)
    if (wctx.glfw_window)
        SDL_SetWindowTitle(static_cast<SDL_Window*>(wctx.glfw_window), title.c_str());
#endif
}

void WindowManager::sync_window_title(WindowContext& wctx)
{
#ifdef SPECTRA_USE_IMGUI
    if (wctx.is_preview || wctx.is_panel || !wctx.ui_ctx || !wctx.ui_ctx->fig_mgr)
        return;
    set_window_title(wctx, os_title(*wctx.ui_ctx));
#else
    (void)wctx;
#endif
}

std::string WindowManager::os_title(const WindowUIContext& ui)
{
#ifdef SPECTRA_USE_IMGUI
    if (ui.title_document && ui.document.path().empty())
        return window_title_for_document("", ui.title_document(), false, ui.title_app_name);
    const DocumentSession& doc = ui.document;
    std::string            fig_title;
    if (ui.fig_mgr && ui.fig_mgr->active_index() != INVALID_FIGURE_ID)
        fig_title = ui.fig_mgr->get_title(ui.fig_mgr->active_index());
    return window_title_for_document(fig_title,
                                     doc.path().empty() ? "" : doc.display_name(),
                                     doc.is_modified(),
                                     ui.title_app_name);
#else
    (void)ui;
    return "Spectra";
#endif
}

// Scale of the display that a window's own units do not have.  Where a window has
// more pixels than units (macOS, Wayland) the picture is scaled by that already.
[[maybe_unused]] static float unit_scale(void* window)
{
    float scale = 1.0f;
#ifdef SPECTRA_USE_GLFW
    glfwGetWindowContentScale(static_cast<GLFWwindow*>(window), &scale, nullptr);
#elif defined(SPECTRA_USE_SDL3)
    scale = SDL_GetWindowDisplayScale(static_cast<SDL_Window*>(window));
#endif
    return scale / pixels_per_window_unit(window);
}

void WindowManager::update_display_scale([[maybe_unused]] WindowContext& wctx)
{
#ifdef SPECTRA_USE_IMGUI
    if (wctx.ui_ctx && wctx.ui_ctx->imgui_ui && wctx.glfw_window)
        wctx.ui_ctx->imgui_ui->set_display_scale(unit_scale(wctx.glfw_window));
#endif
}

// ── Where a window is ───────────────────────────────────────────────────────

namespace
{
struct PlaceNow
{
    WindowRect rect;
    bool       hidden     = true;
    bool       positioned = false;
    bool       maximized  = false;
    bool       minimized  = false;
};

PlaceNow place_now([[maybe_unused]] void* window)
{
    PlaceNow p;
    if (!window)
        return p;
#ifdef SPECTRA_USE_GLFW
    auto* w     = static_cast<GLFWwindow*>(window);
    p.maximized = glfwGetWindowAttrib(w, GLFW_MAXIMIZED) == GLFW_TRUE;
    p.minimized = glfwGetWindowAttrib(w, GLFW_ICONIFIED) == GLFW_TRUE;
    p.hidden    = glfwGetWindowAttrib(w, GLFW_VISIBLE) == GLFW_FALSE && !p.minimized;
    glfwGetWindowSize(w, &p.rect.w, &p.rect.h);
    p.positioned = glfw_places_windows();
    if (p.positioned)
        glfwGetWindowPos(w, &p.rect.x, &p.rect.y);
#elif defined(SPECTRA_USE_SDL3)
    auto*                 w     = static_cast<SDL_Window*>(window);
    const SDL_WindowFlags flags = SDL_GetWindowFlags(w);
    p.maximized                 = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    p.minimized                 = (flags & SDL_WINDOW_MINIMIZED) != 0;
    p.hidden                    = (flags & SDL_WINDOW_HIDDEN) != 0;
    SDL_GetWindowSize(w, &p.rect.w, &p.rect.h);
    const char* driver = SDL_GetCurrentVideoDriver();
    p.positioned       = !driver || std::string_view(driver) != "wayland";
    if (p.positioned)
        SDL_GetWindowPosition(w, &p.rect.x, &p.rect.y);
#endif
    return p;
}
}   // namespace

void WindowManager::placed_at(WindowContext& wctx, const WindowPlacement& at)
{
    wctx.positioned = at.positioned || at.maximized;
    normal_rects_[wctx.id].set(at.rect);
}

void WindowManager::note_place(const WindowContext& wctx)
{
    if (wctx.is_preview || wctx.is_panel || wctx.awaiting_first_frame)
        return;
    const PlaceNow p = place_now(wctx.glfw_window);
    if (!p.hidden && !p.minimized && p.rect.w > 0 && p.rect.h > 0)
        normal_rects_[wctx.id].seen(p.rect, p.maximized, NormalWindowRect::Clock::now());
}

std::optional<WindowPlacement> WindowManager::placement_of(const WindowContext& wctx)
{
    const PlaceNow p = place_now(wctx.glfw_window);
    if (p.hidden)
        return std::nullopt;
    WindowPlacement at{p.rect, unit_scale(wctx.glfw_window), p.positioned, p.maximized};
    if (p.maximized || p.minimized)
    {
        const auto normal = normal_rects_[wctx.id].get(NormalWindowRect::Clock::now());
        if (!normal && p.minimized)
            return std::nullopt;
        at.rect = normal.value_or(p.rect);
    }
    if (at.rect.w <= 0 || at.rect.h <= 0 || !(at.scale > 0.0f))
        return std::nullopt;
    return at;
}

std::pair<uint32_t, uint32_t> WindowManager::new_window_size(
    const Figure*                         figure,
    [[maybe_unused]] const WindowContext* from) const
{
#ifdef SPECTRA_USE_IMGUI
    if (from && from->ui_ctx && from->ui_ctx->imgui_ui && from->glfw_window
        && from->ui_ctx->imgui_ui->display_scale() != 1.0f)
    {
        int w = 0;
        int h = 0;
    #ifdef SPECTRA_USE_GLFW
        glfwGetWindowSize(static_cast<GLFWwindow*>(from->glfw_window), &w, &h);
    #elif defined(SPECTRA_USE_SDL3)
        SDL_GetWindowSize(static_cast<SDL_Window*>(from->glfw_window), &w, &h);
    #endif
        const float scale = from->ui_ctx->imgui_ui->display_scale();
        if (w > 0 && h > 0)
            return {static_cast<uint32_t>(std::lround(static_cast<float>(w) / scale)),
                    static_cast<uint32_t>(std::lround(static_cast<float>(h) / scale))};
    }
#endif
    return {figure && figure->width() ? figure->width() : 800,
            figure && figure->height() ? figure->height() : 600};
}

bool WindowManager::primary_work_area(ScreenWorkArea& out) const
{
#ifdef SPECTRA_USE_GLFW
    GLFWmonitor* mon = glfwGetPrimaryMonitor();
    if (!mon)
        return false;
    glfwGetMonitorWorkarea(mon, &out.x, &out.y, &out.w, &out.h);
    return out.w > 0 && out.h > 0;
#elif defined(SPECTRA_USE_SDL3)
    SDL_Rect r{};
    if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &r))
        return false;
    out = {r.x, r.y, r.w, r.h};
    return out.w > 0 && out.h > 0;
#else
    (void)out;
    return false;
#endif
}

bool WindowManager::next_cascade_position(uint32_t width, uint32_t height, int& x, int& y) const
{
    const WindowContext* anchor = nullptr;
    int                  count  = 0;
    for (const auto* w : active_ptrs_)
    {
        if (!w || w->is_preview || w->is_panel || w->should_close || !w->glfw_window)
            continue;
        if (w->awaiting_first_frame)
            continue;   // not placed yet
        if (!anchor || w->is_focused)
            anchor = w;
        ++count;
    }
    if (!anchor)
        return false;

    int base_x = 0;
    int base_y = 0;
#ifdef SPECTRA_USE_GLFW
    glfwGetWindowPos(static_cast<GLFWwindow*>(anchor->glfw_window), &base_x, &base_y);
#elif defined(SPECTRA_USE_SDL3)
    SDL_GetWindowPosition(static_cast<SDL_Window*>(anchor->glfw_window), &base_x, &base_y);
#else
    return false;
#endif
    ScreenWorkArea wa;
#ifdef SPECTRA_USE_GLFW
    int           mon_count = 0;
    GLFWmonitor** mons      = glfwGetMonitors(&mon_count);
    if (mons && mon_count > 0)
    {
        std::vector<ScreenWorkArea> areas;
        areas.reserve(static_cast<size_t>(mon_count));
        for (int i = 0; i < mon_count; ++i)
        {
            ScreenWorkArea a;
            glfwGetMonitorWorkarea(mons[i], &a.x, &a.y, &a.w, &a.h);
            areas.push_back(a);
        }
        int aw = static_cast<int>(width);
        int ah = static_cast<int>(height);
        if (anchor->glfw_window)
            glfwGetWindowSize(static_cast<GLFWwindow*>(anchor->glfw_window), &aw, &ah);
        int idx = work_area_with_most_overlap(base_x, base_y, aw, ah, areas);
        if (idx >= 0)
            wa = areas[static_cast<size_t>(idx)];
    }
#endif
    if (wa.w <= 0 || wa.h <= 0)
    {
        if (!primary_work_area(wa))
            wa = {};
    }
    auto pos = cascade_window_position(base_x,
                                       base_y,
                                       count,
                                       static_cast<int>(width),
                                       static_cast<int>(height),
                                       wa);
    x        = pos.first;
    y        = pos.second;
    return true;
}

}   // namespace spectra
