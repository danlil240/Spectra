#include "display/grid_display.hpp"

#include <cstdio>
#include <format>
#include <utility>
#include <vector>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

void GridDisplay::on_enable(const DisplayContext&)
{
    status_      = DisplayStatus::Ok;
    status_text_ = "Ready";
}

void GridDisplay::on_disable()
{
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

std::string GridDisplay::serialize_config_blob() const
{
    return std::format(
        "cell_size={:.3f};cell_count={};plane={};color={:.3f},{:.3f},{:.3f};alpha={:.3f};offset={:"
        "3f},{:.3f},{:.3f}",
        cell_size_,
        cell_count_,
        plane_,
        color_[0],
        color_[1],
        color_[2],
        alpha_,
        offset_[0],
        offset_[1],
        offset_[2]);
}

void GridDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    float size      = cell_size_;
    int   count     = cell_count_;
    char  plane[16] = {};
    float r         = color_[0];
    float g         = color_[1];
    float b         = color_[2];
    float alpha     = alpha_;
    float ox        = offset_[0];
    float oy        = offset_[1];
    float oz        = offset_[2];
    if (std::sscanf(
            blob.c_str(),
            "cell_size=%f;cell_count=%d;plane=%15[^;];color=%f,%f,%f;alpha=%f;offset=%f,%f,%f",
            &size,
            &count,
            plane,
            &r,
            &g,
            &b,
            &alpha,
            &ox,
            &oy,
            &oz)
        >= 2)
    {
        cell_size_  = size > 0.0f ? size : cell_size_;
        cell_count_ = count > 0 ? count : cell_count_;
        if (plane[0] != '\0')
            plane_ = plane;
        color_[0]  = r;
        color_[1]  = g;
        color_[2]  = b;
        alpha_     = alpha;
        offset_[0] = ox;
        offset_[1] = oy;
        offset_[2] = oz;
    }
}

void GridDisplay::rebuild_lines()
{
    if (lines_ && lines_cell_size_ == cell_size_ && lines_cell_count_ == cell_count_
        && lines_plane_ == plane_)
        return;
    lines_cell_size_  = cell_size_;
    lines_cell_count_ = cell_count_;
    lines_plane_      = plane_;

    // A point of the plane from its two in-plane coordinates.
    const auto point = [this](float u, float v) -> spectra::ScenePointGpu
    {
        if (plane_ == "xz")
            return {u, 0.0f, v};
        if (plane_ == "yz")
            return {0.0f, u, v};
        return {u, v, 0.0f};
    };

    const float                         half = cell_size_ * static_cast<float>(cell_count_) * 0.5f;
    std::vector<spectra::ScenePointGpu> points;
    points.reserve(static_cast<size_t>(cell_count_ + 1) * 4);
    for (int i = 0; i <= cell_count_; ++i)
    {
        const float t = -half + cell_size_ * static_cast<float>(i);
        points.push_back(point(-half, t));
        points.push_back(point(half, t));
        points.push_back(point(t, -half));
        points.push_back(point(t, half));
    }
    lines_ = make_scene_segments(std::move(points));
    ++lines_id_.generation;
}

void GridDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;
    rebuild_lines();

    SceneEntity entity;
    entity.type                  = type_id();
    entity.label                 = display_name() + " (" + plane_ + ")";
    entity.display_name          = display_name();
    entity.transform.translation = {offset_[0], offset_[1], offset_[2]};
    entity.scale                 = {cell_size_, 1.0, static_cast<double>(cell_count_)};
    entity.color                 = {color_[0], color_[1], color_[2], alpha_};

    ScenePolyline lines;
    lines.id        = lines_id_;
    lines.data      = lines_;
    lines.width     = 1.0f;
    lines.segments  = true;
    entity.polyline = std::move(lines);

    const std::string color_str =
        std::format("{:.3f}, {:.3f}, {:.3f}, {:.3f}", color_[0], color_[1], color_[2], alpha_);
    entity.properties.push_back({"plane", plane_});
    entity.properties.push_back({"cell_size", std::to_string(cell_size_)});
    entity.properties.push_back({"cell_count", std::to_string(cell_count_)});
    entity.properties.push_back({"color", color_str});
    scene.add_entity(std::move(entity));
}

void GridDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    ImGui::TextUnformatted("Grid");
    ImGui::SliderFloat("Cell Size", &cell_size_, 0.1f, 10.0f, "%.2f");
    ImGui::SliderInt("Cell Count", &cell_count_, 1, 200);
    const char* planes[] = {"xy", "xz", "yz"};
    int         current  = plane_ == "xz" ? 1 : (plane_ == "yz" ? 2 : 0);
    if (ImGui::Combo("Plane", &current, planes, 3))
        plane_ = planes[current];
    ImGui::ColorEdit3("Color", color_);
    ImGui::SliderFloat("Alpha", &alpha_, 0.0f, 1.0f, "%.2f");
    ImGui::DragFloat3("Offset", offset_, 0.1f, -100.0f, 100.0f, "%.2f");
#endif
}

}   // namespace spectra::adapters::ros2
