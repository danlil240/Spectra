// commands_animation.cpp — Animation command descriptors.

#include "command_context.hpp"
#include "command_descriptor.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "ui/app/window_ui_context.hpp"
#include "ui/overlay/live_status.hpp"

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

    // Nothing to play: no keyframe or camera track, no on_frame callback, and
    // the Timeline closed.  The animation commands then say so instead of
    // doing nothing.
    auto nothing_to_play = [&timeline_editor, &ui_ctx, &active_figure]()
    {
        const bool panel_open = ui_ctx.imgui_ui && ui_ctx.imgui_ui->is_timeline_visible();
        const bool has_tracks =
            timeline_editor.track_count() > 0 || !ui_ctx.camera_animator.empty();
        const bool has_fig_anim = active_figure && static_cast<bool>(active_figure->anim_.on_frame);
        if (panel_open || has_tracks || has_fig_anim)
            return false;
        ui_ctx.toasts.info_replacing("anim.nothing_to_play",
                                     "No animation in this figure",
                                     "Open the Timeline (T) and add keyframes to animate it");
        return true;
    };

    cmds.push_back({"anim.toggle_play",
                    "Toggle Play/Pause",
                    "Space",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::Play),
                    [&timeline_editor, &ui_ctx, &active_figure, nothing_to_play]()
                    {
                        // A figure with live data and no keyframe or camera
                        // animation: Space pauses / resumes following the newest
                        // samples (same as the live pill; End also resumes).  This
                        // comes first: the clock of a figure fed by on_update()
                        // keeps the timeline playing, and pausing that clock froze
                        // the data with the pill still saying "Following" (and the
                        // next Space only toggled the follow, never the clock).
                        Figure* fig = active_figure;
                        if (fig && timeline_editor.track_count() == 0
                            && ui_ctx.camera_animator.empty())
                        {
                            bool any_live   = false;
                            bool all_follow = true;
                            for (const auto& ax : fig->axes())
                            {
                                if (!ax || !ax->has_presented_buffer())
                                    continue;
                                any_live   = true;
                                all_follow = all_follow && ax->is_presented_buffer_following();
                            }
                            if (any_live)
                            {
                                for (auto& ax : fig->axes_mut())
                                {
                                    if (!ax || !ax->has_presented_buffer())
                                        continue;
                                    if (all_follow)
                                        ui::pause_live_follow(*ax);
                                    else
                                        ui::resume_live_follow(*ax);
                                }
                                return;
                            }
                        }
                        // Always allow pausing/stopping if already playing.
                        if (timeline_editor.is_playing())
                        {
                            timeline_editor.pause();
                            return;
                        }
                        // Guard against Space silently spinning a closed, empty
                        // timeline at 60 FPS on static plots.
                        if (nothing_to_play())
                            return;
                        timeline_editor.toggle_play();
                    }});

    cmds.push_back({"anim.step_back",
                    "Step Frame Back",
                    "[",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::StepBackward),
                    [&timeline_editor, nothing_to_play]()
                    {
                        if (!nothing_to_play())
                            timeline_editor.step_backward();
                    }});

    cmds.push_back({"anim.step_forward",
                    "Step Frame Forward",
                    "]",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::StepForward),
                    [&timeline_editor, nothing_to_play]()
                    {
                        if (!nothing_to_play())
                            timeline_editor.step_forward();
                    }});

    cmds.push_back({"anim.stop",
                    "Stop Playback",
                    "",
                    "Animation",
                    0,
                    [&timeline_editor, nothing_to_play]()
                    {
                        if (!nothing_to_play())
                            timeline_editor.stop();
                    }});

    cmds.push_back({"anim.go_to_start",
                    "Go to Start",
                    "",
                    "Animation",
                    0,
                    [&timeline_editor, nothing_to_play]()
                    {
                        if (!nothing_to_play())
                            timeline_editor.set_playhead(0.0f);
                    }});

    cmds.push_back({"anim.go_to_end",
                    "Go to End",
                    "",
                    "Animation",
                    0,
                    [&timeline_editor, nothing_to_play]()
                    {
                        if (!nothing_to_play())
                            timeline_editor.set_playhead(timeline_editor.duration());
                    }});
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
