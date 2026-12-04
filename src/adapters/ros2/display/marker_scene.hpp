#pragma once

#include <memory>
#include <string>

#include "messages/marker_adapter.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

// The scene entity that draws a marker.  Its transform is the marker's own
// pose, still in the marker's frame.  `id` names the marker's geometry: the
// key stays with the marker, the generation grows when it is modified.  The
// mesh of a mesh resource is added by the caller once its file is loaded.
std::shared_ptr<SceneEntity> build_marker_entity(const MarkerData&  marker,
                                                 SceneResourceId    id,
                                                 const std::string& display_name);

}   // namespace spectra::adapters::ros2
