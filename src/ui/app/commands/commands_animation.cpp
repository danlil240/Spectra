// commands_animation.cpp — Animation command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/figure.hpp>

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/icons.hpp"
#endif

namespace spectra
{

std::vector<CommandDescriptor> make_animation_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& ui_ctx          = ctx.ui_ctx;
    auto& timeline_editor = ui_ctx.timeline_editor;
    auto& active_figure   = *ctx.active_figure;

    cmds.push_back({"anim.toggle_play",
                    "Toggle Play/Pause",
                    "Space",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::Play),
                    [&timeline_editor, &ui_ctx, &active_figure]()
                    {
                        // Always allow pausing/stopping if already playing.
                        if (timeline_editor.is_playing())
                        {
                            timeline_editor.pause();
                            return;
                        }
                        // Guard against Space silently spinning a closed, empty
                        // timeline at 60 FPS on static plots.
                        const bool panel_open =
                            ui_ctx.imgui_ui && ui_ctx.imgui_ui->is_timeline_visible();
                        const bool has_tracks =
                            timeline_editor.track_count() > 0 || !ui_ctx.camera_animator.empty();
                        const bool has_fig_anim =
                            active_figure && static_cast<bool>(active_figure->anim_.on_frame);
                        if (!panel_open && !has_tracks && !has_fig_anim)
                            return;
                        timeline_editor.toggle_play();
                    }});

    cmds.push_back({"anim.step_back",
                    "Step Frame Back",
                    "[",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::StepBackward),
                    [&]() { timeline_editor.step_backward(); }});

    cmds.push_back({"anim.step_forward",
                    "Step Frame Forward",
                    "]",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::StepForward),
                    [&]() { timeline_editor.step_forward(); }});

    cmds.push_back(
        {"anim.stop", "Stop Playback", "", "Animation", 0, [&]() { timeline_editor.stop(); }});

    cmds.push_back({"anim.go_to_start", "Go to Start", "", "Animation", 0, [&]() {
                        timeline_editor.set_playhead(0.0f);
                    }});

    cmds.push_back({"anim.go_to_end", "Go to End", "", "Animation", 0, [&]() {
                        timeline_editor.set_playhead(timeline_editor.duration());
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
