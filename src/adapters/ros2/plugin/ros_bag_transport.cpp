#include "ros_bag_transport.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include <cstdio>
#include <utility>

#include "bag_player.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

RosBagTransport::RosBagTransport(std::function<bool(const Axes&)> shows_bag)
    : shows_bag_(std::move(shows_bag))
{
}

RosBagTransport::Action RosBagTransport::action_for(std::string_view command_id)
{
    if (command_id == "anim.toggle_play")
        return Action::PlayPause;
    if (command_id == "view.home")
        return Action::Start;
    if (command_id == "view.follow_live")
        return Action::End;
    if (command_id == "view.pan_left")
        return Action::StepBack;
    if (command_id == "view.pan_right")
        return Action::StepForward;
    return Action::None;
}

bool RosBagTransport::takes_keys(const Figure* active) const
{
    if (!active)
        return true;
    bool empty = true;
    for (const auto& ax : active->all_axes())
        empty = empty && (!ax || ax->series().empty());
    for (const auto& ax : active->axes())
    {
        if (ax && shows_bag_(*ax))
            return true;
        empty = empty && (!ax || ax->series().empty());
    }
    return empty;
}

PlotXAxis RosBagTransport::x_axis(const Axes& ax)
{
    const Rect&      vp = ax.viewport();
    const AxisLimits xl = ax.x_limits();
    return {static_cast<double>(vp.x),
            static_cast<double>(vp.w),
            static_cast<double>(xl.min),
            static_cast<double>(xl.max)};
}

void RosBagTransport::run(Action action, BagPlayer& player, std::span<Figure* const> figures) const
{
    if (!player.is_open())
        return;
    auto step = [&](double direction)
    {
        PlotXAxis axis;
        axis.width_px = 0.0;   // invalid: the step is then 1 % of the bag
        for (Figure* fig : figures)
        {
            if (!fig || axis.valid())
                continue;
            for (const auto& ax : fig->axes())
            {
                if (ax && shows_bag_(*ax))
                {
                    axis = x_axis(*ax);
                    break;
                }
            }
        }
        player.seek(player.playhead_sec()
                    + direction * playhead_key_step(axis, player.duration_sec()));
    };
    switch (action)
    {
        case Action::None:
            break;
        case Action::PlayPause:
            player.toggle_play();
            break;
        case Action::Start:
            player.seek_begin();
            break;
        case Action::End:
            player.seek(player.duration_sec());
            break;
        case Action::StepBack:
            step(-1.0);
            break;
        case Action::StepForward:
            step(1.0);
            break;
    }
}

void RosBagTransport::draw(BagPlayer& player, std::span<Figure* const> figures)
{
#ifdef SPECTRA_USE_IMGUI
    if (!player.is_open())
        return;
    const ImGuiIO& io = ImGui::GetIO();
    // A click, not the end of a drag, on the numbers of the time axis: in the plot itself
    // a click selects.
    const bool click = ImGui::IsMouseReleased(ImGuiMouseButton_Left)
                       && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < 9.0f
                       && io.KeyMods == ImGuiMod_None && !io.WantCaptureMouse;
    for (Figure* fig : figures)
    {
        if (!fig)
            continue;
        for (const auto& ax : fig->axes())
        {
            if (!ax || !shows_bag_(*ax))
                continue;
            const PlotXAxis axis   = x_axis(*ax);
            const Rect&     vp     = ax->viewport();
            const float     bottom = vp.y + vp.h;
            if (click && io.MousePos.x >= vp.x && io.MousePos.x <= vp.x + vp.w
                && io.MousePos.y > bottom && io.MousePos.y <= bottom + ImGui::GetFontSize() * 1.8f)
                player.seek(pixel_to_bag_time(axis,
                                              static_cast<double>(io.MousePos.x),
                                              player.duration_sec()));

            const double playhead = player.playhead_sec();
            if (!playhead_visible(axis, playhead))
                continue;
            const float x = static_cast<float>(playhead_pixel_x(axis, playhead));

            // The line is a button in a window of its own, so that a drag on
            // it scrubs the bag instead of panning the plot.
            const float grab = static_cast<float>(PLAYHEAD_GRAB_PX);
            ImGui::PushID(ax.get());
            char name[64];
            std::snprintf(name,
                          sizeof(name),
                          "##bag_playhead_%p",
                          static_cast<const void*>(ax.get()));
            ImGui::SetNextWindowPos(ImVec2(x - grab, vp.y));
            ImGui::SetNextWindowSize(ImVec2(2.0f * grab, vp.h));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
            constexpr ImGuiWindowFlags flags =
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
                | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav
                | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
            bool active = false;
            if (ImGui::Begin(name, nullptr, flags))
            {
                spectra::ui::raise_current_window_to_canvas_overlay();
                ImGui::InvisibleButton("##line", ImVec2(2.0f * grab, vp.h));
                active = ImGui::IsItemActive();
                if (active && io.MouseDelta.x != 0.0f)
                    player.seek(pixel_to_bag_time(axis,
                                                  static_cast<double>(io.MousePos.x),
                                                  player.duration_sec()));
                if (active || ImGui::IsItemHovered())
                {
                    active = true;
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                }
            }
            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopID();
            spectra::ui::canvas_overlay_draw_list()->AddLine(
                ImVec2(x, vp.y),
                ImVec2(x, vp.y + vp.h),
                spectra::ui::to_imu32(spectra::ui::theme().accent),
                active ? 2.5f : 1.5f);
        }
    }
#else
    (void)player;
    (void)figures;
#endif
}

}   // namespace spectra::adapters::ros2
