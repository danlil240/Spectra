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
    auto& timeline_editor = ctx.ui_ctx.timeline_editor;

    cmds.push_back({"anim.toggle_play",
                    "Toggle Play/Pause",
                    "Space",
                    "Animation",
                    static_cast<uint16_t>(ui::Icon::Play),
                    [&, active_figure = ctx.active_figure]()
                    {
                        // A figure with live data and no animation: Space
                        // pauses / resumes following the newest samples
                        // (same as the status bar pill; End also resumes).
                        Figure* fig = active_figure ? *active_figure : nullptr;
                        if (fig && timeline_editor.track_count() == 0
                            && !timeline_editor.is_playing())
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
