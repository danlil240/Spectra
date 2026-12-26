// GLFW callback trampolines and input callback implementations for WindowManager.
// Extracted from window_manager.cpp — these are pure event-routing functions
// with no dependency on window lifecycle state.

#include "window_manager.hpp"

#include "platform/window_system/win32_glfw_hook.hpp"
#include <spectra/logger.hpp>

#include "render/vulkan/window_context.hpp"
#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_impl_glfw.h>

    #include <spectra/figure_registry.hpp>
    #include "ui/figures/figure_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
#endif

#include <string>

namespace spectra
{

void WindowManager::request_redraw(const char* reason)
{
    if (redraw_request_handler_)
        redraw_request_handler_(reason, 0);
}

void WindowManager::request_redraw(const char* reason, const WindowContext& of)
{
    // A tab carried out of its window: the window under it shows the drop zones.
    if (redraw_request_handler_)
        redraw_request_handler_(reason, has_preview_window() ? 0 : of.id);
}

// --- GLFW callback trampolines ---

#ifdef SPECTRA_USE_GLFW

WindowContext* WindowManager::find_by_glfw_window(GLFWwindow* window) const
{
    for (auto& w : windows_)
    {
        if (w->glfw_window == window)
            return w.get();
    }
    return nullptr;
}

WindowContext* WindowManager::owner_of(GLFWwindow* window) const
{
    const auto it = panel_windows_.find(window);
    return it == panel_windows_.end() ? find_by_glfw_window(window) : find_window(it->second);
}

void WindowManager::glfw_framebuffer_size_callback(GLFWwindow* window, int width, int height)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx || width <= 0 || height <= 0)
        return;

    wctx->needs_resize   = true;
    wctx->pending_width  = static_cast<uint32_t>(width);
    wctx->pending_height = static_cast<uint32_t>(height);
    wctx->resize_time    = std::chrono::steady_clock::now();
    // On Wayland a new scale of the display is reported before the framebuffer
    // has its new size, which the interface's scale also depends on.
    mgr->update_display_scale(*wctx);
    mgr->request_redraw("resize");

    // Only pump during Win32 title-bar move / edge resize (modal loop blocks tick()).
    if (win32_window_in_size_move(window))
        mgr->request_interactive_frame();

    SPECTRA_LOG_DEBUG("window_manager",
                      "Window " + std::to_string(wctx->id) + " resize: " + std::to_string(width)
                          + "x" + std::to_string(height));
}

void WindowManager::glfw_window_close_callback(GLFWwindow* window)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx)
        return;

    SPECTRA_LOG_TRACE("input", "Window {} close requested", wctx->id);
    if (!mgr->confirm_close(*wctx))
    {
        glfwSetWindowShouldClose(window, GLFW_FALSE);   // prompt shown instead
        return;
    }
    wctx->should_close = true;
    mgr->pending_close_ids_.push_back(wctx->id);
}

void WindowManager::glfw_content_scale_callback(GLFWwindow* window, float, float)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (WindowContext* wctx = mgr ? mgr->find_by_glfw_window(window) : nullptr)
    {
        mgr->update_display_scale(*wctx);
        mgr->request_redraw("display scale", *wctx);
    }
}

void WindowManager::glfw_window_pos_callback(GLFWwindow* window, int, int)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (const WindowContext* wctx = mgr ? mgr->find_by_glfw_window(window) : nullptr)
        mgr->note_place(*wctx);
}

void WindowManager::glfw_window_size_callback(GLFWwindow* window, int, int)
{
    glfw_window_pos_callback(window, 0, 0);
}

void WindowManager::glfw_window_maximize_callback(GLFWwindow* window, int)
{
    glfw_window_pos_callback(window, 0, 0);
}

void WindowManager::glfw_window_refresh_callback(GLFWwindow* window)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx)
        return;

    // Win32 fires this during WM_ENTERSIZEMOVE (title-bar move / edge resize).
    // Sync framebuffer size and keep the render loop alive while the OS modal
    // loop would otherwise stall glfwWaitEvents.
    int width  = 0;
    int height = 0;
    glfwGetFramebufferSize(window, &width, &height);
    if (width > 0 && height > 0)
    {
        wctx->needs_resize   = true;
        wctx->pending_width  = static_cast<uint32_t>(width);
        wctx->pending_height = static_cast<uint32_t>(height);
        wctx->resize_time    = std::chrono::steady_clock::now();
    }
    mgr->request_redraw("refresh");
    if (win32_window_in_size_move(window))
        mgr->request_interactive_frame();
}

void WindowManager::glfw_window_focus_callback(GLFWwindow* window, int focused)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx)
        return;

    SPECTRA_LOG_TRACE("input", "Window {} focus {}", wctx->id, focused ? "gained" : "lost");
    wctx->is_focused = (focused != 0);
    if (focused)
        wctx->z_order = mgr->next_z_order_++;
    else if (wctx->ui_ctx)
    {
        wctx->ui_ctx->input_handler.on_focus_lost();
        wctx->ui_ctx->alt_tap.cancel();
    }
    mgr->request_redraw("focus");
    #ifdef SPECTRA_USE_IMGUI
    // Forward focus event to ImGui for this window's context
    if (wctx->imgui_context && wctx->ui_ctx)
    {
        ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
        ImGui_ImplGlfw_WindowFocusCallback(window, focused);
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
    }
    #endif
}

void WindowManager::install_glfw_lifecycle_callbacks(GLFWwindow* glfw_win)
{
    if (!glfw_win)
        return;
    connect_wayland_drag();
    glfwSetFramebufferSizeCallback(glfw_win, glfw_framebuffer_size_callback);
    glfwSetWindowCloseCallback(glfw_win, glfw_window_close_callback);
    glfwSetWindowFocusCallback(glfw_win, glfw_window_focus_callback);
    glfwSetWindowRefreshCallback(glfw_win, glfw_window_refresh_callback);
    glfwSetWindowContentScaleCallback(glfw_win, glfw_content_scale_callback);
    glfwSetWindowPosCallback(glfw_win, glfw_window_pos_callback);
    glfwSetWindowSizeCallback(glfw_win, glfw_window_size_callback);
    glfwSetWindowMaximizeCallback(glfw_win, glfw_window_maximize_callback);
    install_win32_interactive_hook(glfw_win, this);
}

void WindowManager::install_input_callbacks(WindowContext& wctx)
{
    auto* glfw_win = static_cast<GLFWwindow*>(wctx.glfw_window);
    if (glfw_win)
    {
        install_glfw_lifecycle_callbacks(glfw_win);
        // Input callbacks
        glfwSetCursorPosCallback(glfw_win, glfw_cursor_pos_callback);
        glfwSetMouseButtonCallback(glfw_win, glfw_mouse_button_callback);
        glfwSetScrollCallback(glfw_win, glfw_scroll_callback);
        glfwSetKeyCallback(glfw_win, glfw_key_callback);
        glfwSetCharCallback(glfw_win, glfw_char_callback);
        glfwSetCursorEnterCallback(glfw_win, glfw_cursor_enter_callback);
        glfwSetDropCallback(glfw_win, glfw_drop_callback);
    }
}

// --- Full GLFW input callbacks for windows with UI ---

void WindowManager::glfw_cursor_pos_callback(GLFWwindow* window, double x, double y)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx || !wctx->ui_ctx)
        return;

    #ifdef SPECTRA_USE_IMGUI
    auto& ui = *wctx->ui_ctx;

    // Switch to this window's ImGui context so input is routed correctly.
    // We passed install_callbacks=false during init, so we must forward
    // events to ImGui manually.
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    if (wctx->imgui_context)
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
    ImGui_ImplGlfw_CursorPosCallback(window, x, y);
    mgr->request_redraw("mouse_move", *wctx);
    ui.event_cursor_x     = x;
    ui.event_cursor_y     = y;
    ui.event_cursor_valid = true;

    auto& input_handler = ui.input_handler;
    auto& imgui_ui      = ui.imgui_ui;
    auto& dock_system   = ui.dock_system;

    if (ui.cmd_palette.is_open())
    {
        ui.pointer_move_pending = true;
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

    bool input_is_dragging =
        input_handler.is_any_drag_active() || input_handler.is_measure_tracking();

    if (!input_is_dragging && imgui_ui
        && (imgui_ui->wants_capture_mouse() || imgui_ui->is_tab_interacting()))
    {
        // Hover here is last frame's: a move off a window onto the plot ends
        // up here too.  The frame replays it once ImGui lets go.
        ui.pointer_move_pending = true;
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }
    ui.pointer_move_pending = false;

    if (!input_is_dragging && dock_system.is_split())
    {
        SplitPane* root = dock_system.split_view().root();
        if (root)
        {
            SplitPane* pane = root->find_at_point(static_cast<float>(x), static_cast<float>(y));
            if (pane && pane->is_leaf())
            {
                FigureId fi = pane->figure_index();
                if (mgr->registry_)
                {
                    Figure* pfig = mgr->registry_->get(fi);
                    if (pfig)
                        input_handler.set_figure(pfig);
                }
            }
        }
    }

    input_handler.on_mouse_move(x, y);

    // Restore previous ImGui context
    if (prev_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    #else
    (void)x;
    (void)y;
    #endif
}

void WindowManager::glfw_mouse_button_callback(GLFWwindow* window, int button, int action, int mods)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    SPECTRA_LOG_TRACE("input",
                      "Mouse button {} {} (mods={})",
                      button,
                      action == 1 ? "press" : "release",
                      mods);

    // Track mouse release for tab drag (callback-based).
    // This runs before the ui_ctx check so it catches events on preview windows too.
    // It may be a false one (see on_drag_button_released()).
    if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_RELEASE)
        mgr->on_drag_button_released();

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx || !wctx->ui_ctx)
        return;

    #ifdef SPECTRA_USE_IMGUI
    auto& ui = *wctx->ui_ctx;

    // Switch to this window's ImGui context for correct input routing
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    if (wctx->imgui_context)
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
    ImGui_ImplGlfw_MouseButtonCallback(window, button, action, mods);
    ui.alt_tap.cancel();
    mgr->request_redraw("mouse_button");

    auto& input_handler = ui.input_handler;
    auto& imgui_ui      = ui.imgui_ui;
    auto& dock_system   = ui.dock_system;

    // The release of a drag that was running when the palette opened still
    // ends it: the plot would follow the mouse once the palette closes.
    if (ui.cmd_palette.is_open() && !(action == GLFW_RELEASE && input_handler.is_any_drag_active()))
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

    // Where the pointer was when this button event happened (see
    // WindowUIContext::event_cursor_x), not where it is by now.
    double x = 0.0;
    double y = 0.0;
    if (ui.event_cursor_valid)
    {
        x = ui.event_cursor_x;
        y = ui.event_cursor_y;
    }
    else
    {
        glfwGetCursorPos(window, &x, &y);
    }

    bool input_is_dragging = input_handler.is_any_drag_active();

    if (!input_is_dragging && imgui_ui
        && (imgui_ui->wants_capture_mouse() || imgui_ui->is_tab_interacting()))
    {
        constexpr int GLFW_RELEASE_VAL = 0;
        if (action == GLFW_RELEASE_VAL)
            input_handler.on_mouse_button(button, action, mods, x, y);
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

    if (!input_is_dragging && dock_system.is_split())
    {
        SplitPane* root = dock_system.split_view().root();
        if (root)
        {
            SplitPane* pane = root->find_at_point(static_cast<float>(x), static_cast<float>(y));
            if (pane && pane->is_leaf())
            {
                FigureId fi = pane->figure_index();
                if (mgr->registry_)
                {
                    Figure* pfig = mgr->registry_->get(fi);
                    if (pfig)
                        input_handler.set_figure(pfig);
                }
            }
        }
    }

    input_handler.on_mouse_button(button, action, mods, x, y);

    // Restore previous ImGui context
    if (prev_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    #else
    (void)button;
    (void)action;
    (void)mods;
    #endif
}

void WindowManager::glfw_scroll_callback(GLFWwindow* window, double x_offset, double y_offset)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx || !wctx->ui_ctx)
        return;

    SPECTRA_LOG_TRACE("input", "Scroll x={} y={}", x_offset, y_offset);

    #ifdef SPECTRA_USE_IMGUI
    auto& ui = *wctx->ui_ctx;

    // Switch to this window's ImGui context for correct input routing
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    if (wctx->imgui_context)
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
    ImGui_ImplGlfw_ScrollCallback(window, x_offset, y_offset);
    ui.alt_tap.cancel();
    mgr->request_redraw("scroll", *wctx);

    auto& input_handler = ui.input_handler;
    auto& imgui_ui      = ui.imgui_ui;
    auto& dock_system   = ui.dock_system;
    auto& cmd_palette   = ui.cmd_palette;

    if (cmd_palette.is_open())
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }
    // Hit-tested where the pointer is now: it may have left a panel since the
    // last frame.
    double cx = 0.0;
    double cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    if (imgui_ui
        && imgui_ui->wants_capture_mouse_at(static_cast<float>(cx), static_cast<float>(cy)))
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

    if (dock_system.is_split())
    {
        SplitPane* root = dock_system.split_view().root();
        if (root)
        {
            SplitPane* pane = root->find_at_point(static_cast<float>(cx), static_cast<float>(cy));
            if (pane && pane->is_leaf())
            {
                FigureId fi = pane->figure_index();
                if (mgr->registry_)
                {
                    Figure* pfig = mgr->registry_->get(fi);
                    if (pfig)
                    {
                        input_handler.set_figure(pfig);
                        input_handler.set_visible_height(pane->content_bounds().h);
                    }
                }
            }
        }
    }

    // Scroll events carry no modifiers: read them (Shift / Ctrl / Alt pick
    // the zoom axis).
    int scroll_mods = 0;
    if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS
        || glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS)
        scroll_mods |= GLFW_MOD_SHIFT;
    if (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS
        || glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS)
        scroll_mods |= GLFW_MOD_CONTROL;
    if (glfwGetKey(window, GLFW_KEY_LEFT_ALT) == GLFW_PRESS
        || glfwGetKey(window, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS)
        scroll_mods |= GLFW_MOD_ALT;
    input_handler.on_scroll(x_offset, y_offset, cx, cy, scroll_mods);

    // Restore previous ImGui context
    if (prev_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    #else
    (void)x_offset;
    (void)y_offset;
    #endif
}

void WindowManager::glfw_key_callback(GLFWwindow* window,
                                      int         key,
                                      int         scancode,
                                      int         action,
                                      int         mods)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->owner_of(window);
    if (!wctx || !wctx->ui_ctx)
        return;

    #ifdef SPECTRA_USE_IMGUI
    auto& ui = *wctx->ui_ctx;

    // Switch to this window's ImGui context for correct input routing
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    if (wctx->imgui_context)
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
    ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, mods);
    mgr->request_redraw("key");

    auto& input_handler = ui.input_handler;
    auto& imgui_ui      = ui.imgui_ui;
    auto& shortcut_mgr  = ui.shortcut_mgr;

    SPECTRA_LOG_TRACE("input",
                      "Key {} {} (mods={})",
                      key,
                      action == 1 ? "press" : (action == 0 ? "release" : "repeat"),
                      mods);

    // While Settings is capturing a new keybinding, let ImGui see every key
    // without triggering live application commands.
    if (ui.settings_panel.is_capturing_shortcut())
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

        #ifndef __APPLE__   // there Alt is Option, which types
    if (ui.alt_tap.on_key(key, action, mods, glfwGetTime()) && imgui_ui
        && !input_handler.is_any_drag_active())
        imgui_ui->on_alt_tapped();
        #endif

    // Never hijack text-editing keys (Delete, Ctrl+C/X/V/Z, etc.) while an
    // ImGui text input has focus: only the shortcuts that no text field uses, and
    // for that of the command palette only Escape.
    const bool    want_text_input  = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
    constexpr int GLFW_PRESS_VAL_  = 1;
    constexpr int GLFW_MOD_CTRL_   = 0x0002;
    constexpr int GLFW_KEY_DELETE_ = 261;
    constexpr int GLFW_KEY_ESC_    = 256;
    // A modal dialog (Settings, export, confirm prompts) owns the keyboard:
    // no shortcut may act on the plot behind it.  So does an open list or menu; a key
    // that was down before it opened is still released.
    if (imgui_ui && (imgui_ui->modal_open() || (imgui_ui->popup_open() && action != GLFW_RELEASE)))
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }
    // Shortcuts go by the printed letter, not by the position on a US keyboard.
    int layout_key = key;
        #ifndef __EMSCRIPTEN__
    if (key != GLFW_KEY_UNKNOWN)
        layout_key =
            layout_shortcut_key(key, glfwGetKeyName(key, scancode), glfwGetKeyName(GLFW_KEY_A, 0));
        #endif
    // A panel got the keyboard with F6: Delete or G is not for the plot then.
    if (imgui_ui && action != GLFW_RELEASE && imgui_ui->panel_has_keys()
        && !is_shortcut_in_panel(layout_key, mods))
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }
    bool is_app_shortcut = false;
    if (action == GLFW_PRESS_VAL_)
    {
        if (want_text_input)
            is_app_shortcut =
                key == GLFW_KEY_ESC_
                || (!ui.cmd_palette.is_open() && is_shortcut_in_text_field(layout_key, mods));
        else
            is_app_shortcut = ((mods & GLFW_MOD_CTRL_) != 0 || key == GLFW_KEY_DELETE_
                               || key == GLFW_KEY_ESC_ || is_function_key(key));
    }
    if (imgui_ui && imgui_ui->panel_uses_key(layout_key, mods))
        is_app_shortcut = false;
    if (is_app_shortcut && shortcut_mgr.on_key(layout_key, action, mods))
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

    if (imgui_ui && imgui_ui->wants_capture_keyboard())
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }
    if (shortcut_mgr.on_key(layout_key, action, mods))
    {
        if (prev_ctx)
            ImGui::SetCurrentContext(prev_ctx);
        return;
    }

    input_handler.on_key(layout_key, action, mods);

    // Restore previous ImGui context
    if (prev_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    #else
    (void)scancode;
    (void)key;
    (void)action;
    (void)mods;
    #endif
}

void WindowManager::glfw_char_callback(GLFWwindow* window, unsigned int codepoint)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->owner_of(window);
    if (!wctx || !wctx->ui_ctx)
        return;

    #ifdef SPECTRA_USE_IMGUI
    // Switch to this window's ImGui context and forward char event
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    if (wctx->imgui_context)
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
    ImGui_ImplGlfw_CharCallback(window, codepoint);
    mgr->request_redraw("char");
    if (prev_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    #else
    (void)codepoint;
    #endif
}

void WindowManager::glfw_cursor_enter_callback(GLFWwindow* window, int entered)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    if (!wctx || !wctx->ui_ctx)
        return;

    SPECTRA_LOG_TRACE("input", "Cursor {} window {}", entered ? "entered" : "left", wctx->id);

    #ifdef SPECTRA_USE_IMGUI
    if (!entered)
        wctx->ui_ctx->input_handler.clear_cursor_readout();

    // Switch to this window's ImGui context and forward cursor enter/leave
    ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
    if (wctx->imgui_context)
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(wctx->imgui_context));
    ImGui_ImplGlfw_CursorEnterCallback(window, entered);
    mgr->request_redraw("cursor_enter", *wctx);
    if (prev_ctx)
        ImGui::SetCurrentContext(prev_ctx);
    #else
    (void)entered;
    #endif
}

void WindowManager::glfw_drop_callback(GLFWwindow* window, int count, const char** paths)
{
    auto* mgr = static_cast<WindowManager*>(glfwGetWindowUserPointer(window));
    if (!mgr || !paths)
        return;

    WindowContext* wctx = mgr->find_by_glfw_window(window);
    uint32_t       wid  = wctx ? wctx->id : 0;

    // The drop lands where the cursor is: a CSV dropped on a subplot is
    // plotted there, not on the first axes.
    double cx = 0.0;
    double cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    mgr->drop_x_              = static_cast<float>(cx);
    mgr->drop_y_              = static_cast<float>(cy);
    mgr->drop_position_valid_ = true;
    for (int i = 0; i < count; ++i)
        mgr->dispatch_file_drop(wid, paths[i]);
    mgr->drop_position_valid_ = false;
}

#else

// Stubs when GLFW is not available
void WindowManager::glfw_framebuffer_size_callback(GLFWwindow*, int, int) {}
void WindowManager::glfw_window_close_callback(GLFWwindow*) {}
void WindowManager::glfw_window_focus_callback(GLFWwindow*, int) {}
void WindowManager::glfw_window_refresh_callback(GLFWwindow*) {}
void WindowManager::glfw_content_scale_callback(GLFWwindow*, float, float) {}
void WindowManager::glfw_window_pos_callback(GLFWwindow*, int, int) {}
void WindowManager::glfw_window_size_callback(GLFWwindow*, int, int) {}
void WindowManager::glfw_window_maximize_callback(GLFWwindow*, int) {}

void WindowManager::install_glfw_lifecycle_callbacks(GLFWwindow*) {}
void WindowManager::glfw_cursor_pos_callback(GLFWwindow*, double, double) {}
void WindowManager::glfw_mouse_button_callback(GLFWwindow*, int, int, int) {}
void WindowManager::glfw_scroll_callback(GLFWwindow*, double, double) {}
void WindowManager::glfw_key_callback(GLFWwindow*, int, int, int, int) {}
void WindowManager::glfw_char_callback(GLFWwindow*, unsigned int) {}
void WindowManager::glfw_cursor_enter_callback(GLFWwindow*, int) {}
void WindowManager::glfw_drop_callback(GLFWwindow*, int, const char**) {}

void WindowManager::install_input_callbacks(WindowContext& wctx)
{
    (void)wctx;
}

WindowContext* WindowManager::find_by_glfw_window(GLFWwindow*) const
{
    return nullptr;
}

#endif

}   // namespace spectra
