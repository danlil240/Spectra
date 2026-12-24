#include "ros_bag_transport.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "bag_player.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/readout_format.hpp"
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

std::vector<RosBagTransport::Value> RosBagTransport::values_at(const Axes& ax, double sec)
{
    std::vector<Value> values;
    for (const auto& series : ax.series())
    {
        const auto* line = dynamic_cast<const LineSeries*>(series.get());
        if (!line || !line->visible())
            continue;
        const double x     = sec - line->x_offset();
        size_t       first = 0;
        size_t       last  = line->point_count();   // the first sample after `x`
        while (first < last)
        {
            const size_t middle = first + (last - first) / 2;
            if (line->x_at(middle) <= x)
                first = middle + 1;
            else
                last = middle;
        }
        Value value{line->label(), line->color()};
        if (last > 0)
        {
            value.value = line->y_at(last - 1) + line->y_offset();
            value.known = std::isfinite(value.value);
        }
        values.push_back(std::move(value));
    }
    return values;
}

#ifdef SPECTRA_USE_IMGUI
namespace
{

// The values at the playhead, in a box beside its line at the bottom of the plot (the
// legend is at the top).
void draw_values(const std::vector<RosBagTransport::Value>& values, const Rect& plot, float line_x)
{
    constexpr size_t MAX_ROWS = 12;
    const auto&      theme    = spectra::ui::theme();
    ImDrawList*      dl       = spectra::ui::canvas_overlay_draw_list();
    const float      row_h    = ImGui::GetTextLineHeight();
    const float      pad      = row_h * 0.4f;
    const float      mark     = row_h * 0.5f;

    struct Row
    {
        std::string label, value;
        ImU32       color;
    };
    std::vector<Row> rows;
    float            label_w = 0.0f, value_w = 0.0f;
    for (const RosBagTransport::Value& v : values)
    {
        if (rows.size() == MAX_ROWS)
            break;
        Row row{values.size() > 1 ? v.label : std::string(),
                v.known ? spectra::ui::format_readout_value(v.value, 6) : std::string("-"),
                ImGui::ColorConvertFloat4ToU32(ImVec4(v.color.r, v.color.g, v.color.b, 1.0f))};
        label_w = std::max(label_w, ImGui::CalcTextSize(row.label.c_str()).x);
        value_w = std::max(value_w, ImGui::CalcTextSize(row.value.c_str()).x);
        rows.push_back(std::move(row));
    }
    if (rows.empty())
        return;
    const float gap    = label_w > 0.0f ? pad * 2.0f : 0.0f;
    const float width  = pad + mark + pad + label_w + gap + value_w + pad;
    const float height = pad * 2.0f + row_h * static_cast<float>(rows.size());
    if (width > plot.w || height > plot.h)
        return;
    float x = line_x + pad;
    if (x + width > plot.x + plot.w)
        x = std::max(plot.x, line_x - pad - width);
    const float y = plot.y + plot.h - pad - height;
    dl->AddRectFilled(ImVec2(x, y),
                      ImVec2(x + width, y + height),
                      spectra::ui::to_imu32(theme.bg_elevated, 0.92f),
                      4.0f);
    dl->AddRect(ImVec2(x, y),
                ImVec2(x + width, y + height),
                spectra::ui::to_imu32(theme.border_default),
                4.0f);
    float row_y = y + pad;
    for (const Row& row : rows)
    {
        const float mark_y = row_y + (row_h - mark) * 0.5f;
        dl->AddRectFilled(ImVec2(x + pad, mark_y),
                          ImVec2(x + pad + mark, mark_y + mark),
                          row.color);
        const float text_x = x + pad + mark + pad;
        dl->AddText(ImVec2(text_x, row_y),
                    spectra::ui::to_imu32(theme.text_secondary),
                    row.label.c_str());
        dl->AddText(ImVec2(x + width - pad - ImGui::CalcTextSize(row.value.c_str()).x, row_y),
                    spectra::ui::to_imu32(theme.text_primary),
                    row.value.c_str());
        row_y += row_h;
    }
}

}   // namespace
#endif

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
            draw_values(values_at(*ax, playhead), vp, x);
        }
    }
#else
    (void)player;
    (void)figures;
#endif
}

}   // namespace spectra::adapters::ros2
