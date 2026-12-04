#include "display/vector_display.hpp"

#include <algorithm>
#include <format>
#include <utility>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

void VectorArrow::draw_settings()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::PushID(key);
    ImGui::Checkbox(name, &visible);
    if (visible)
    {
        ImGui::Indent();
        ImGui::SliderFloat("Scale",
                           &scale,
                           0.001f,
                           100.0f,
                           std::format("%.3g m per {}", unit).c_str(),
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Width",
                           &width,
                           0.005f,
                           1.0f,
                           "%.3f m",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
        edit_color("Color", color);
        ImGui::Unindent();
    }
    ImGui::PopID();
#endif
}

void VectorArrow::write_config(ConfigWriter& out) const
{
    const std::string prefix = key;
    out.set(prefix, visible);
    out.set(prefix + "_scale", scale);
    out.set(prefix + "_width", width);
    out.set(prefix + "_color", color);
}

void VectorArrow::read_config(const ConfigReader& in)
{
    const std::string prefix = key;
    in.get(prefix, visible);
    in.get(prefix + "_scale", scale, 0.001f, 100.0f);
    in.get(prefix + "_width", width, 0.005f, 1.0f);
    in.get(prefix + "_color", color);
}

bool VectorArrow::apply(SceneEntity& entity, const spectra::vec3& vector) const
{
    const double value  = spectra::vec3_length(vector);
    const double length = value * static_cast<double>(scale);
    if (!visible || !(length > 1e-4) || length > 1e6)
        return false;

    SceneArrow arrow;
    arrow.direction    = vector;
    arrow.shaft_width  = static_cast<double>(width);
    arrow.head_width   = arrow.shaft_width * 2.5;
    arrow.head_length  = std::min(arrow.shaft_width * 4.0, length * 0.5);
    arrow.shaft_length = length - arrow.head_length;
    entity.arrow       = arrow;
    entity.color       = color;
    entity.properties.push_back(
        {key, std::format("{:.4g}, {:.4g}, {:.4g} {}", vector.x, vector.y, vector.z, unit)});
    return true;
}

}   // namespace spectra::adapters::ros2
