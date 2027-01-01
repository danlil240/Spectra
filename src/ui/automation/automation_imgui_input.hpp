#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include "imgui.h"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/window/window_manager.hpp"

namespace spectra::automation
{

struct ScopedImGuiContext
{
    WindowUIContext* ui_ctx;
    ImGuiContext*    prev;
    ImGuiContext*    win;

    explicit ScopedImGuiContext(WindowUIContext* ctx)
        : ui_ctx(ctx), prev(ImGui::GetCurrentContext()), win(nullptr)
    {
        if (ui_ctx && ui_ctx->imgui_ui)
        {
            win = ui_ctx->imgui_ui->imgui_context();
            if (win)
                ImGui::SetCurrentContext(win);
        }
    }

    ~ScopedImGuiContext()
    {
        if (win && prev != win)
            ImGui::SetCurrentContext(prev);
    }

    bool active() const { return win != nullptr; }
};

inline void inject_mouse_click(WindowUIContext* ui_ctx, double x, double y, int btn)
{
    ScopedImGuiContext scope(ui_ctx);
    if (!scope.active())
        return;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(static_cast<float>(x), static_cast<float>(y));
    io.AddMouseButtonEvent(btn, true);
    io.AddMouseButtonEvent(btn, false);
}

inline void inject_scroll(WindowUIContext* ui_ctx, double x, double y, double dx, double dy)
{
    ScopedImGuiContext scope(ui_ctx);
    if (!scope.active())
        return;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(static_cast<float>(x), static_cast<float>(y));
    io.AddMouseWheelEvent(static_cast<float>(dx), static_cast<float>(dy));
}

inline bool tab_drag_active(WindowUIContext* ui_ctx)
{
    if (!ui_ctx)
        return false;
    if (ui_ctx->tab_drag_controller.is_active())
        return true;
    return ui_ctx->imgui_ui && ui_ctx->imgui_ui->is_tab_interacting();
}

inline void cancel_tab_drag_capture(WindowUIContext* ui_ctx)
{
    if (!ui_ctx)
        return;
    if (ui_ctx->tab_drag_controller.is_active())
        ui_ctx->tab_drag_controller.cancel();
    if (ui_ctx->imgui_ui)
        ui_ctx->imgui_ui->cancel_tab_drag_state();
}

inline void dismiss_ui_capture(WindowUIContext* ui_ctx)
{
    cancel_tab_drag_capture(ui_ctx);
    if (ui_ctx && ui_ctx->imgui_ui)
        ui_ctx->imgui_ui->dismiss_automation_capture();
}

// One event of a key, the way of a real one: ImGui first, then whoever has the keyboard.
inline void inject_key_event(WindowUIContext* ui_ctx, int key, bool down, int mods)
{
    ScopedImGuiContext scope(ui_ctx);
    if (scope.active())
        ui_ctx->imgui_ui->add_headless_key_event(key, down, mods);
    // An injected key is released at once: no time passes.
    WindowManager::route_key(*ui_ctx, key, down ? 1 : 0, mods, 0.0);
}

// Presses and releases @p key with @p mods held, whose own keys go down before it
// and up after it as on a keyboard.
inline void inject_key(WindowUIContext* ui_ctx, int key, int mods)
{
    constexpr int MODIFIERS = 4;     // Shift, Ctrl, Alt, Super: bits 0 to 3
    constexpr int LEFT      = 340;   // the left key of the first; the others follow
    int           held      = 0;
    for (int i = 0; i < MODIFIERS; ++i)
    {
        if (mods & (1 << i))
            inject_key_event(ui_ctx, LEFT + i, true, held |= 1 << i);
    }
    inject_key_event(ui_ctx, key, true, held);
    inject_key_event(ui_ctx, key, false, held);
    for (int i = MODIFIERS - 1; i >= 0; --i)
    {
        if (mods & (1 << i))
            inject_key_event(ui_ctx, LEFT + i, false, held &= ~(1 << i));
    }
}

}   // namespace spectra::automation

#endif   // SPECTRA_USE_IMGUI
