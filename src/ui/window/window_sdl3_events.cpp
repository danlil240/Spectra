// window_sdl3_events.cpp — SDL3 event pump for WindowManager.
// Parallel to window_glfw_callbacks.cpp; defines process_sdl3_events()
// as a WindowManager member function.

#ifdef SPECTRA_USE_SDL3

    #include "window_manager.hpp"

    #include <spectra/logger.hpp>

    #include <SDL3/SDL.h>

    #include "render/vulkan/window_context.hpp"
    #include "sdl3_key_map.hpp"
    #include "ui/app/window_ui_context.hpp"

    #ifdef SPECTRA_USE_IMGUI
        #include <imgui.h>
        #include <imgui_impl_sdl3.h>
        #include <imgui_impl_vulkan.h>

        #include "ui/figures/figure_manager.hpp"
        #include "ui/imgui/imgui_integration.hpp"
    #endif

    #include <chrono>

namespace spectra
{

void WindowManager::process_sdl3_events()
{
    SDL_Event event;
    while (SDL_PollEvent(&event))
    {
    #ifdef SPECTRA_USE_IMGUI
        // Forward every event to each window's ImGui context so ImGui can
        // consume mouse/keyboard input before we route to our input handlers.
        for (auto* wctx : active_ptrs_)
        {
            if (!wctx || !wctx->ui_ctx || !wctx->ui_ctx->imgui_ui)
                continue;
            ImGuiContext* prev = ImGui::GetCurrentContext();
            ImGuiContext* wc   = static_cast<ImGuiContext*>(wctx->imgui_context);
            if (wc)
                ImGui::SetCurrentContext(wc);
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (prev && prev != wc)
                ImGui::SetCurrentContext(prev);
        }

        // A panel's own window: ImGui has its input, the Spectra window it
        // belongs to draws it and gets the keyboard shortcuts.
        if (const SDL_Window* of = SDL_GetWindowFromEvent(&event))
        {
            const SDL_WindowID id = SDL_GetWindowID(const_cast<SDL_Window*>(of));
            const auto         panel =
                panel_windows_.find(reinterpret_cast<void*>(static_cast<intptr_t>(id)));
            WindowContext* owner =
                panel == panel_windows_.end() ? nullptr : find_window(panel->second);
            if (owner)
            {
                request_redraw("panel_input", *owner);
                const SDL_WindowID main =
                    SDL_GetWindowID(static_cast<SDL_Window*>(owner->glfw_window));
                if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
                    event.key.windowID = main;
                else
                    continue;
            }
        }
    #endif

        switch (event.type)
        {
            case SDL_EVENT_QUIT:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (wctx && !wctx->should_close && confirm_close(*wctx))
                    {
                        wctx->should_close = true;
                        request_close(wctx->id);
                    }
                }
                break;
            }

            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.window.windowID)
                    {
                        if (confirm_close(*wctx))
                        {
                            wctx->should_close = true;
                            request_close(wctx->id);
                        }
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_WINDOW_FOCUS_GAINED:
            case SDL_EVENT_WINDOW_FOCUS_LOST:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.window.windowID)
                    {
                        wctx->is_focused = (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
                        if (wctx->is_focused)
                            wctx->z_order = next_z_order_++;
                        else if (wctx->ui_ctx)
                        {
                            wctx->ui_ctx->input_handler.on_focus_lost();
                            wctx->ui_ctx->alt_tap.cancel();
                        }
                        request_redraw("focus");
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            {
                for (auto* wctx : active_ptrs_)
                    if (wctx
                        && SDL_GetWindowID(static_cast<SDL_Window*>(wctx->glfw_window))
                               == event.window.windowID)
                    {
                        update_display_scale(*wctx);
                        request_redraw("display scale", *wctx);
                    }
                break;
            }

            case SDL_EVENT_WINDOW_MOVED:
            case SDL_EVENT_WINDOW_MAXIMIZED:
            case SDL_EVENT_WINDOW_RESTORED:
            {
                for (const auto* wctx : active_ptrs_)
                    if (wctx && wctx->glfw_window
                        && SDL_GetWindowID(static_cast<SDL_Window*>(wctx->glfw_window))
                               == event.window.windowID)
                        note_place(*wctx);
                break;
            }

            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.window.windowID)
                    {
                        int pw = 0, ph = 0;
                        SDL_GetWindowSizeInPixels(sdl_win, &pw, &ph);
                        if (pw > 0 && ph > 0)
                        {
                            wctx->needs_resize   = true;
                            wctx->pending_width  = static_cast<uint32_t>(pw);
                            wctx->pending_height = static_cast<uint32_t>(ph);
                            wctx->resize_time    = std::chrono::steady_clock::now();
                            update_display_scale(*wctx);
                        }
                        note_place(*wctx);
                        request_redraw("sdl_resize");
                        SPECTRA_LOG_DEBUG("window_manager",
                                          "Window {} resize: {}x{}",
                                          wctx->id,
                                          pw,
                                          ph);
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_MOUSE_MOTION:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.motion.windowID)
                    {
    #ifdef SPECTRA_USE_IMGUI
                        if (wctx->ui_ctx)
                        {
                            auto& ui            = *wctx->ui_ctx;
                            auto& input_handler = ui.input_handler;
                            auto& imgui_ui      = ui.imgui_ui;
                            auto& dock_system   = ui.dock_system;

                            ui.event_cursor_x     = event.motion.x;
                            ui.event_cursor_y     = event.motion.y;
                            ui.event_cursor_valid = true;
                            if (ui.cmd_palette.is_open())
                            {
                                ui.pointer_move_pending = true;
                                request_redraw("sdl_mouse_move", *wctx);
                                break;
                            }

                            bool input_is_dragging = input_handler.is_any_drag_active()
                                                     || input_handler.is_measure_tracking();

                            ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
                            if (wctx->imgui_context)
                                ImGui::SetCurrentContext(
                                    static_cast<ImGuiContext*>(wctx->imgui_context));

                            if (!input_is_dragging && imgui_ui
                                && (imgui_ui->wants_capture_mouse()
                                    || imgui_ui->is_tab_interacting()))
                            {
                                ui.pointer_move_pending = true;
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_mouse_move", *wctx);
                                break;
                            }
                            ui.pointer_move_pending = false;

                            if (!input_is_dragging && dock_system.is_split())
                            {
                                auto* root = dock_system.split_view().root();
                                if (root)
                                {
                                    auto* pane =
                                        root->find_at_point(static_cast<float>(event.motion.x),
                                                            static_cast<float>(event.motion.y));
                                    if (pane && pane->is_leaf() && registry_)
                                    {
                                        auto* pfig = registry_->get(pane->figure_index());
                                        if (pfig)
                                            input_handler.set_figure(pfig);
                                    }
                                }
                            }

                            input_handler.on_mouse_move(event.motion.x, event.motion.y);

                            if (prev_ctx)
                                ImGui::SetCurrentContext(prev_ctx);
                        }
    #else
                        if (wctx->ui_ctx)
                            wctx->ui_ctx->input_handler.on_mouse_move(event.motion.x,
                                                                      event.motion.y);
    #endif
                        request_redraw("sdl_mouse_move", *wctx);
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
            {
                int action = (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ? 1 : 0;
                int button = sdl3_to_spectra_mouse_button(event.button.button);
                int mods   = sdl3_to_spectra_mods(SDL_GetModState());

                // Callback-based mouse release tracking (tab drag)
                if (button == 0 && action == 0)
                    on_drag_button_released();

                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.button.windowID)
                    {
    #ifdef SPECTRA_USE_IMGUI
                        if (wctx->ui_ctx)
                        {
                            auto& ui            = *wctx->ui_ctx;
                            auto& input_handler = ui.input_handler;
                            auto& imgui_ui      = ui.imgui_ui;
                            auto& dock_system   = ui.dock_system;
                            ui.alt_tap.cancel();

                            // A release still ends the drag that was running
                            // when the palette opened.
                            if (ui.cmd_palette.is_open()
                                && !(event.type == SDL_EVENT_MOUSE_BUTTON_UP
                                     && input_handler.is_any_drag_active()))
                            {
                                request_redraw("sdl_mouse_button");
                                break;
                            }

                            ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
                            if (wctx->imgui_context)
                                ImGui::SetCurrentContext(
                                    static_cast<ImGuiContext*>(wctx->imgui_context));

                            bool input_is_dragging = input_handler.is_any_drag_active();

                            if (!input_is_dragging && imgui_ui
                                && (imgui_ui->wants_capture_mouse()
                                    || imgui_ui->is_tab_interacting()))
                            {
                                if (action == 0)
                                    input_handler.on_mouse_button(button,
                                                                  action,
                                                                  mods,
                                                                  event.button.x,
                                                                  event.button.y);
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_mouse_button");
                                break;
                            }

                            if (!input_is_dragging && dock_system.is_split())
                            {
                                auto* root = dock_system.split_view().root();
                                if (root)
                                {
                                    auto* pane =
                                        root->find_at_point(static_cast<float>(event.button.x),
                                                            static_cast<float>(event.button.y));
                                    if (pane && pane->is_leaf() && registry_)
                                    {
                                        auto* pfig = registry_->get(pane->figure_index());
                                        if (pfig)
                                            input_handler.set_figure(pfig);
                                    }
                                }
                            }

                            input_handler.on_mouse_button(button,
                                                          action,
                                                          mods,
                                                          event.button.x,
                                                          event.button.y);

                            if (prev_ctx)
                                ImGui::SetCurrentContext(prev_ctx);
                        }
    #else
                        if (wctx->ui_ctx)
                            wctx->ui_ctx->input_handler.on_mouse_button(button,
                                                                        action,
                                                                        mods,
                                                                        event.button.x,
                                                                        event.button.y);
    #endif
                        request_redraw("sdl_mouse_button");
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_MOUSE_WHEEL:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.wheel.windowID)
                    {
    #ifdef SPECTRA_USE_IMGUI
                        if (wctx->ui_ctx)
                        {
                            auto& ui            = *wctx->ui_ctx;
                            auto& input_handler = ui.input_handler;
                            auto& imgui_ui      = ui.imgui_ui;
                            auto& cmd_palette   = ui.cmd_palette;
                            ui.alt_tap.cancel();

                            ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
                            if (wctx->imgui_context)
                                ImGui::SetCurrentContext(
                                    static_cast<ImGuiContext*>(wctx->imgui_context));

                            if (cmd_palette.is_open())
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_scroll", *wctx);
                                break;
                            }
                            // Hit-tested where the pointer is now: it may have
                            // left a panel since the last frame.
                            float cx = 0.0f, cy = 0.0f;
                            SDL_GetMouseState(&cx, &cy);
                            if (imgui_ui && imgui_ui->wants_capture_mouse_at(cx, cy))
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_scroll", *wctx);
                                break;
                            }

                            auto& dock_system = ui.dock_system;
                            if (dock_system.is_split())
                            {
                                auto* root = dock_system.split_view().root();
                                if (root)
                                {
                                    auto* pane = root->find_at_point(static_cast<float>(cx),
                                                                     static_cast<float>(cy));
                                    if (pane && pane->is_leaf() && registry_)
                                    {
                                        auto* pfig = registry_->get(pane->figure_index());
                                        if (pfig)
                                        {
                                            input_handler.set_figure(pfig);
                                            input_handler.set_visible_height(
                                                pane->content_bounds().h);
                                        }
                                    }
                                }
                            }

                            input_handler.on_scroll(event.wheel.x,
                                                    event.wheel.y,
                                                    cx,
                                                    cy,
                                                    sdl3_to_spectra_mods(SDL_GetModState()));

                            if (prev_ctx)
                                ImGui::SetCurrentContext(prev_ctx);
                        }
    #else
                        if (wctx->ui_ctx)
                        {
                            float cx = 0.0f, cy = 0.0f;
                            SDL_GetMouseState(&cx, &cy);
                            wctx->ui_ctx->input_handler.on_scroll(
                                event.wheel.x,
                                event.wheel.y,
                                cx,
                                cy,
                                sdl3_to_spectra_mods(SDL_GetModState()));
                        }
    #endif
                        request_redraw("sdl_scroll", *wctx);
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
            {
                int key    = sdl3_to_spectra_key(event.key.key);
                int action = (event.type == SDL_EVENT_KEY_DOWN) ? (event.key.repeat ? 2 : 1) : 0;
                int mods   = sdl3_to_spectra_mods(event.key.mod);

                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.key.windowID)
                    {
    #ifdef SPECTRA_USE_IMGUI
                        if (wctx->ui_ctx && key != -1)
                        {
                            ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
                            if (wctx->imgui_context)
                                ImGui::SetCurrentContext(
                                    static_cast<ImGuiContext*>(wctx->imgui_context));

                            auto& ui            = *wctx->ui_ctx;
                            auto& input_handler = ui.input_handler;
                            auto& imgui_ui      = ui.imgui_ui;
                            auto& shortcut_mgr  = ui.shortcut_mgr;

                            if (ui.settings_panel.is_capturing_shortcut())
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_key");
                                break;
                            }

        #ifndef __APPLE__   // there Alt is Option, which types
                            if (ui.alt_tap.on_key(key,
                                                  action,
                                                  mods,
                                                  static_cast<double>(event.key.timestamp) * 1e-9)
                                && imgui_ui && !input_handler.is_any_drag_active())
                                imgui_ui->on_alt_tapped();
        #endif

                            // A modal dialog owns the keyboard: no shortcut may
                            // act on the plot behind it.  So does an open list or
                            // menu; a key that was down before it opened is still
                            // released.
                            if (imgui_ui
                                && (imgui_ui->modal_open()
                                    || (imgui_ui->popup_open()
                                        && event.type == SDL_EVENT_KEY_DOWN)))
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_key");
                                break;
                            }

                            // A panel got the keyboard with F6: Delete or G is
                            // not for the plot then.
                            if (imgui_ui && event.type == SDL_EVENT_KEY_DOWN
                                && imgui_ui->panel_has_keys() && !is_shortcut_in_panel(key, mods))
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_key");
                                break;
                            }

                            const bool want_text_input =
                                ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
                            constexpr int SDL_PRESS_VAL_  = 1;
                            constexpr int SDL_MOD_CTRL_   = 0x0002;
                            constexpr int SDL_KEY_DELETE_ = 261;
                            constexpr int SDL_KEY_ESC_    = 256;
                            bool          is_app_shortcut = false;
                            if (action == SDL_PRESS_VAL_)
                            {
                                if (want_text_input)
                                    is_app_shortcut = key == SDL_KEY_ESC_
                                                      || (!ui.cmd_palette.is_open()
                                                          && is_shortcut_in_text_field(key, mods));
                                else
                                    is_app_shortcut =
                                        ((mods & SDL_MOD_CTRL_) != 0 || key == SDL_KEY_DELETE_
                                         || key == SDL_KEY_ESC_ || is_function_key(key));
                            }
                            if (imgui_ui && imgui_ui->panel_uses_key(key, mods))
                                is_app_shortcut = false;
                            if (is_app_shortcut && shortcut_mgr.on_key(key, action, mods))
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_key");
                                break;
                            }

                            if (imgui_ui && imgui_ui->wants_capture_keyboard())
                            {
                                if (prev_ctx)
                                    ImGui::SetCurrentContext(prev_ctx);
                                request_redraw("sdl_key");
                                break;
                            }

                            // InputHandler::on_key delegates to shortcut_mgr_ first; do not
                            // invoke shortcut_mgr.on_key() a second time.
                            input_handler.on_key(key, action, mods);

                            if (prev_ctx)
                                ImGui::SetCurrentContext(prev_ctx);
                        }
    #else
                        if (wctx->ui_ctx && key != -1)
                            wctx->ui_ctx->input_handler.on_key(key, action, mods);
    #endif
                        request_redraw("sdl_key");
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_TEXT_INPUT:
            {
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.text.windowID)
                    {
                        // ImGui_ImplSDL3_ProcessEvent already handled this above.
                        request_redraw("sdl_text");
                        break;
                    }
                }
                break;
            }

            case SDL_EVENT_DROP_FILE:
            {
                // Same routing as the GLFW drop callback.  event.drop.data is
                // owned by SDL and valid until the next SDL_PollEvent.
                uint32_t wid = 0;
                for (auto* wctx : active_ptrs_)
                {
                    if (!wctx || !wctx->glfw_window)
                        continue;
                    auto* sdl_win = static_cast<SDL_Window*>(wctx->glfw_window);
                    if (SDL_GetWindowID(sdl_win) == event.drop.windowID)
                    {
                        wid = wctx->id;
                        break;
                    }
                }
                dispatch_file_drop(wid, event.drop.data);
                break;
            }

            default:
                break;
        }
    }
}

}   // namespace spectra

#endif   // SPECTRA_USE_SDL3
