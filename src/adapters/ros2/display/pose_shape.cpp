#include "display/pose_shape.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include "scene/covariance_ellipsoid.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

void edit_color(const char* label, spectra::Color& color, bool alpha)
{
#ifdef SPECTRA_USE_IMGUI
    float rgba[4]{color.r, color.g, color.b, color.a};
    if (alpha ? ImGui::ColorEdit4(label, rgba, ImGuiColorEditFlags_AlphaBar)
              : ImGui::ColorEdit3(label, rgba))
        color = {rgba[0], rgba[1], rgba[2], rgba[3]};
#else
    (void)label;
    (void)color;
    (void)alpha;
#endif
}

void PoseShape::draw_settings()
{
#ifdef SPECTRA_USE_IMGUI
    int shape = axes ? 1 : 0;
    if (ImGui::Combo("Shape", &shape, "Arrow\0Axes\0"))
        axes = shape == 1;
    ImGui::SliderFloat("Length",
                       &length,
                       0.02f,
                       10.0f,
                       "%.2f m",
                       ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
    if (!axes)
        edit_color("Color", color);
#endif
}

void PoseShape::write_config(ConfigWriter& out) const
{
    out.set("shape", axes ? "axes" : "arrow");
    out.set("length", length);
    out.set("color", color);
}

void PoseShape::read_config(const ConfigReader& in)
{
    std::string shape;
    if (in.get("shape", shape))
        axes = shape == "axes";
    in.get("length", length, 0.02f, 10.0f);
    in.get("color", color);
}

void PoseShape::apply(SceneEntity& entity) const
{
    const double size = static_cast<double>(length);
    if (axes)
    {
        entity.axes = SceneAxes{size};
        return;
    }
    SceneArrow arrow;
    arrow.shaft_length = size * 0.75;
    arrow.shaft_width  = size * 0.08;
    arrow.head_length  = size * 0.25;
    arrow.head_width   = size * 0.2;
    entity.arrow       = arrow;
    entity.color       = color;
}

void CovarianceShape::draw_settings()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::Checkbox("Position Covariance", &visible);
    if (!visible)
        return;
    ImGui::SliderFloat("Sigmas", &sigmas, 0.5f, 5.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    edit_color("Covariance Color", color);
#endif
}

void CovarianceShape::write_config(ConfigWriter& out) const
{
    out.set("covariance", visible);
    out.set("covariance_sigmas", sigmas);
    out.set("covariance_color", color);
}

void CovarianceShape::read_config(const ConfigReader& in)
{
    in.get("covariance", visible);
    in.get("covariance_sigmas", sigmas, 0.5f, 5.0f);
    in.get("covariance_color", color);
}

bool CovarianceShape::apply(SceneEntity&               entity,
                            const PoseCovarianceFrame& frame,
                            const spectra::Transform&  frame_pose) const
{
    if (!visible)
        return false;
    const auto ellipsoid = position_covariance_ellipsoid(frame.covariance);
    if (!ellipsoid)
        return false;

    // The covariance is given along the axes of the message's frame, not of the
    // pose.  An axis without uncertainty keeps some thickness, so that a planar
    // estimate shows as an ellipse.
    const double        diameter = 2.0 * static_cast<double>(sigmas);
    const spectra::vec3 size     = ellipsoid->sigma * diameter;
    const double        thinnest = std::max(size.x * 0.01, 1e-4);

    entity.primitive = ScenePrimitive::Sphere;
    entity.transform =
        frame_pose.compose(spectra::Transform{frame.pose.translation, ellipsoid->rotation});
    entity.scale = {size.x, std::max(size.y, thinnest), std::max(size.z, thinnest)};
    entity.color = color;
    entity.properties.push_back({"sigma_m",
                                 std::format("{:.4g}, {:.4g}, {:.4g}",
                                             ellipsoid->sigma.x,
                                             ellipsoid->sigma.y,
                                             ellipsoid->sigma.z)});
    return true;
}

std::shared_ptr<const SceneInstanceData> make_pose_instances(
    const std::vector<spectra::Transform>& poses,
    const spectra::vec3&                   origin,
    double                                 start,
    double                                 length,
    double                                 width)
{
    auto data = std::make_shared<SceneInstanceData>();
    data->instances.reserve(poses.size());
    for (const spectra::Transform& pose : poses)
    {
        const spectra::vec3 x      = spectra::quat_rotate(pose.rotation, {1.0, 0.0, 0.0});
        const spectra::vec3 y      = spectra::quat_rotate(pose.rotation, {0.0, 1.0, 0.0});
        const spectra::vec3 z      = spectra::quat_rotate(pose.rotation, {0.0, 0.0, 1.0});
        const spectra::vec3 centre = pose.translation - origin + x * (start + length * 0.5);
        if (!std::isfinite(centre.x + centre.y + centre.z))
            continue;
        spectra::SceneInstanceGpu instance;
        const spectra::vec3       columns[4]{y * width, z * width, x * length, centre};
        for (size_t column = 0; column < 4; ++column)
        {
            instance.rows[column]     = static_cast<float>(columns[column].x);
            instance.rows[4 + column] = static_cast<float>(columns[column].y);
            instance.rows[8 + column] = static_cast<float>(columns[column].z);
        }
        data->instances.push_back(instance);
        data->bounds.include(centre);
    }
    data->bounds.expand(std::max(length, width) * 0.5);
    return data;
}

}   // namespace spectra::adapters::ros2
