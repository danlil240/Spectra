#pragma once

#include "display_plugin.hpp"
#include "scene/scene_geometry.hpp"

namespace spectra::adapters::ros2
{

class GridDisplay : public DisplayPlugin
{
   public:
    std::string type_id() const override { return "grid"; }
    std::string display_name() const override { return "Grid"; }
    std::string icon() const override { return "#"; }

    std::vector<std::string> compatible_message_types() const override { return {}; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;
    void        on_enable(const DisplayContext& context) override;
    void        on_disable() override;
    void        submit_renderables(SceneManager& scene) override;
    void        draw_inspector_ui() override;

    float              cell_size() const { return cell_size_; }
    int                cell_count() const { return cell_count_; }
    const std::string& plane() const { return plane_; }

   private:
    float       cell_size_{1.0f};
    int         cell_count_{20};
    std::string plane_{"xy"};
    float       color_[3]{0.45f, 0.45f, 0.45f};
    float       alpha_{0.6f};
    float       offset_[3]{0.0f, 0.0f, 0.0f};

    // Lines of the last size, count and plane.
    void                                  rebuild_lines();
    SceneResourceId                       lines_id_{next_scene_key(), 0};
    std::shared_ptr<const ScenePointData> lines_;
    float                                 lines_cell_size_{0.0f};
    int                                   lines_cell_count_{0};
    std::string                           lines_plane_;
};

}   // namespace spectra::adapters::ros2
