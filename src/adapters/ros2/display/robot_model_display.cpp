#include "display/robot_model_display.hpp"

#include <algorithm>
#include <exception>
#include <limits>
#include <utility>

#include "display/config_blob.hpp"
#include "display/serialized_message.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

namespace
{
constexpr const char* kDefaultTopic     = "/robot_description";
constexpr const char* kStringType       = "std_msgs/msg/String";
constexpr const char* kJointStateType   = "sensor_msgs/msg/JointState";
constexpr size_t      kMaxShownWarnings = 30;

constexpr spectra::Color kDefaultVisualColor{0.8f, 0.8f, 0.8f, 1.0f};
constexpr spectra::Color kCollisionColor{0.6f, 0.6f, 0.8f, 1.0f};

const char* joint_type_name(UrdfJointType type)
{
    switch (type)
    {
        case UrdfJointType::Revolute:
            return "revolute";
        case UrdfJointType::Continuous:
            return "continuous";
        case UrdfJointType::Prismatic:
            return "prismatic";
        case UrdfJointType::Fixed:
            return "fixed";
        case UrdfJointType::Floating:
            return "floating";
        case UrdfJointType::Planar:
            return "planar";
        case UrdfJointType::Unknown:
            break;
    }
    return "unknown";
}

const char* geometry_name(UrdfGeometryType type)
{
    switch (type)
    {
        case UrdfGeometryType::Box:
            return "box";
        case UrdfGeometryType::Cylinder:
            return "cylinder";
        case UrdfGeometryType::Sphere:
            return "sphere";
        case UrdfGeometryType::Mesh:
            return "mesh";
        case UrdfGeometryType::Unsupported:
            break;
    }
    return "unsupported";
}

void fill_input(std::array<char, 256>& input, const std::string& text)
{
    input.fill('\0');
    text.copy(input.data(), input.size() - 1);
}

std::string absolute_name(const std::string& name)
{
    return name.empty() || name.front() == '/' ? name : "/" + name;
}
}   // namespace

RobotModelDisplay::RobotModelDisplay()
{
    topic_ = kDefaultTopic;
    fill_input(node_input_, parameter_node_);
    fill_input(parameter_input_, parameter_name_);
    fill_input(joint_topic_input_, joint_state_topic_);
}

void RobotModelDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    // A bag often lacks the description of its robot: a live one serves.  Joint states
    // are those of the bag.
    node_       = context.live_node ? context.live_node : context.node;
    joint_node_ = context.node;
#endif
    bag_topics_ = context.bag_topics;
    change_source();
    joint_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for robot description";
}

void RobotModelDisplay::on_disable()
{
    drop_source();
#ifdef SPECTRA_USE_ROS2
    joint_sub_.reset();
    joint_node_.reset();
    node_.reset();
#endif
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void RobotModelDisplay::on_destroy()
{
    on_disable();
    robot_      = {};
    kinematics_ = {};
    parts_.clear();
    link_poses_.clear();
    link_index_.clear();
    joint_positions_.clear();
    warnings_.clear();
    description_xml_.clear();
    parse_error_.clear();
}

void RobotModelDisplay::on_update(float)
{
    if (source_ == Source::Topic)
        ensure_description();
    else
        ensure_parameter();
    ensure_joint_states();

    take_inbox();
    update_meshes();
    update_poses();
    if (status_ != DisplayStatus::Disabled)
        update_status();
}

void RobotModelDisplay::take_inbox()
{
    std::optional<std::string> description;
    {
        std::lock_guard<std::mutex> lock(inbox_->mutex);
        description = std::exchange(inbox_->description, std::nullopt);
        for (const auto& [name, position] : inbox_->joints)
            joint_positions_[name] = position;
        inbox_->joints.clear();
#ifdef SPECTRA_USE_ROS2
        if (std::exchange(inbox_->parameter_answered, false))
        {
            request_pending_ = false;
            source_status_   = inbox_->parameter_error;
        }
#endif
    }
    if (description && *description != description_xml_)
        apply_description(*description);
}

void RobotModelDisplay::apply_description(const std::string& xml)
{
    description_xml_       = xml;
    UrdfParseResult result = UrdfParser::parse_string(xml);
    if (result.ok && result.robot.links.empty())
    {
        result.ok    = false;
        result.error = "The robot description has no links";
    }
    if (!result.ok)
    {
        parse_error_ = result.error;
        result.robot = {};
    }
    else
    {
        parse_error_.clear();
    }
    robot_      = std::move(result.robot);
    warnings_   = std::move(result.warnings);
    kinematics_ = RobotKinematics(robot_);
    if (kinematics_.ignored_joints() > 0)
        warnings_.push_back(std::to_string(kinematics_.ignored_joints())
                            + " joints do not fit into a link tree and are ignored");

    link_index_.clear();
    for (size_t i = 0; i < robot_.links.size(); ++i)
        link_index_.emplace(robot_.links[i].name, i);
    link_poses_.clear();
    build_parts();
}

void RobotModelDisplay::build_parts()
{
    parts_.clear();

    std::unordered_map<std::string, const UrdfJoint*> joint_of;
    for (const auto& joint : robot_.joints)
        joint_of.emplace(joint.child_link, &joint);

    std::unordered_map<std::string, size_t> labels;
    const auto add = [&](size_t link_index, const UrdfShape& shape, bool collision)
    {
        const UrdfLink&     link     = robot_.links[link_index];
        const UrdfGeometry& geometry = shape.geometry;

        Part part;
        part.link      = link_index;
        part.collision = collision;
        part.origin    = shape.origin;
        part.color     = collision ? kCollisionColor : shape.color.value_or(kDefaultVisualColor);

        auto entity   = std::make_shared<SceneEntity>();
        entity->type  = std::string("robot_") + geometry_name(geometry.type);
        entity->label = shape.name.empty() ? link.name : link.name + "/" + shape.name;
        if (collision)
            entity->label += " (collision)";
        if (const size_t count = ++labels[entity->label]; count > 1)
            entity->label += " " + std::to_string(count);
        entity->display_name = display_name();
        entity->frame_id     = link.name;
        entity->color        = part.color;
        entity->properties   = {{"link", link.name},
                                {"shape", collision ? "collision" : "visual"},
                                {"geometry", geometry_name(geometry.type)}};

        switch (geometry.type)
        {
            case UrdfGeometryType::Box:
                entity->primitive = ScenePrimitive::Cube;
                entity->scale     = geometry.box_size;
                entity->properties.push_back({"size",
                                              std::format("{:.4g}, {:.4g}, {:.4g}",
                                                          geometry.box_size.x,
                                                          geometry.box_size.y,
                                                          geometry.box_size.z)});
                break;
            case UrdfGeometryType::Cylinder:
                entity->primitive = ScenePrimitive::Cylinder;
                entity->scale     = {geometry.radius * 2.0, geometry.radius * 2.0, geometry.length};
                entity->properties.push_back({"radius", std::format("{:.4g}", geometry.radius)});
                entity->properties.push_back({"length", std::format("{:.4g}", geometry.length)});
                break;
            case UrdfGeometryType::Sphere:
                entity->primitive = ScenePrimitive::Sphere;
                entity->scale =
                    spectra::vec3{geometry.radius, geometry.radius, geometry.radius} * 2.0;
                entity->properties.push_back({"radius", std::format("{:.4g}", geometry.radius)});
                break;
            case UrdfGeometryType::Mesh:
                part.mesh_uri = geometry.mesh_filename;
                entity->scale = geometry.mesh_scale;
                entity->properties.push_back({"mesh", geometry.mesh_filename});
                break;
            case UrdfGeometryType::Unsupported:
                return;
        }

        if (const auto joint = joint_of.find(link.name); joint != joint_of.end())
        {
            part.joint = joint->second->name;
            entity->properties.push_back({"joint", joint->second->name});
            entity->properties.push_back({"parent_link", joint->second->parent_link});
            entity->properties.push_back({"joint_type", joint_type_name(joint->second->type)});
            entity->properties.push_back({"joint_position", "unknown"});   // stays the last one
        }
        part.entity = std::move(entity);
        parts_.push_back(std::move(part));
    };

    for (size_t i = 0; i < robot_.links.size(); ++i)
    {
        for (const auto& shape : robot_.links[i].visuals)
            add(i, shape, false);
        for (const auto& shape : robot_.links[i].collisions)
            add(i, shape, true);
    }
}

void RobotModelDisplay::update_meshes()
{
    for (Part& part : parts_)
    {
        // Files of shapes that are switched off are not read.
        if (part.mesh_uri.empty() || part.mesh_state != MeshState::Loading || !shown(part))
            continue;
        if (!part.mesh)
        {
            if (meshes_ == nullptr)
                continue;
            part.mesh = meshes_->request(part.mesh_uri, ignore_up_axis_);
        }
        part.mesh_state = part.mesh->state();
        if (part.mesh_state != MeshState::Ready)
            continue;
        // As in RViz, the colours of the file win over the URDF material.
        const bool file_colors = !part.collision && part.mesh->has_colors();
        part.entity->mesh      = part.mesh->mesh(file_colors);
        if (file_colors)
            part.color = {1.0f, 1.0f, 1.0f, 1.0f};
    }
}

void RobotModelDisplay::update_poses()
{
    RobotKinematics::TfLookup lookup;
    if (tf_buffer_ != nullptr && !fixed_frame_.empty())
    {
        lookup = [this](const std::string& link) -> std::optional<spectra::Transform>
        {
            const std::string frame = tf_prefix_ + link;
            if (frame == fixed_frame_)
                return spectra::Transform{};
            const NearestTransform found = tf_buffer_->lookup_nearest(fixed_frame_, frame, 0);
            return found.ok ? std::optional(found.transform) : std::nullopt;
        };
    }
    link_poses_ = kinematics_.resolve(joint_positions_, lookup);
}

void RobotModelDisplay::update_status()
{
    if (!parse_error_.empty())
    {
        status_      = DisplayStatus::Error;
        status_text_ = parse_error_;
        return;
    }
    status_ = DisplayStatus::Warn;
    if (robot_.links.empty())
    {
        status_text_ = source_status_.empty() ? "Waiting for robot description" : source_status_;
        return;
    }

    size_t      failed  = 0;
    size_t      loading = 0;
    std::string first_error;
    for (const Part& part : parts_)
    {
        if (part.mesh_uri.empty() || !shown(part))
            continue;
        if (part.mesh_state == MeshState::Loading)
            ++loading;
        if (part.mesh_state == MeshState::Failed && ++failed == 1)
            first_error = part.mesh->error();
    }
    const UrdfLink* first_missing = nullptr;
    size_t          missing       = 0;
    for (size_t i = 0; i < link_poses_.size(); ++i)
    {
        if (link_poses_[i].source == LinkPoseSource::Missing && ++missing == 1)
            first_missing = &robot_.links[i];
    }

    if (failed > 0)
        status_text_ = std::to_string(failed) + " meshes not loaded: " + first_error;
    else if (missing > 0)
        status_text_ = std::format("No transform from {} to {} of {} links, first {}{}",
                                   fixed_frame_.empty() ? "(no fixed frame)" : fixed_frame_,
                                   missing,
                                   robot_.links.size(),
                                   tf_prefix_,
                                   first_missing->name);
    else if (loading > 0)
        status_text_ = "Loading " + std::to_string(loading) + " meshes";
    else if (!warnings_.empty())
        status_text_ = warnings_.front();
    else
    {
        status_      = DisplayStatus::Ok;
        status_text_ = std::to_string(robot_.links.size()) + " links, "
                       + std::to_string(robot_.joints.size()) + " joints";
    }
}

void RobotModelDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_ || link_poses_.size() != robot_.links.size())
        return;

    for (Part& part : parts_)
    {
        if (!shown(part) || (!part.mesh_uri.empty() && part.mesh_state != MeshState::Ready))
            continue;
        SceneEntity& entity = *part.entity;
        entity.transform    = link_poses_[part.link].pose.compose(part.origin);
        entity.color        = part.color;
        entity.color.a *= alpha_;
        if (const auto it = joint_positions_.find(part.joint); it != joint_positions_.end())
            entity.properties.back().value = std::to_string(it->second);
        scene.add_entity(part.entity);
    }

    if (show_frame_axes_)
    {
        for (size_t i = 0; i < robot_.links.size(); ++i)
        {
            SceneEntity entity;
            entity.type         = "tf_frame";
            entity.label        = robot_.links[i].name + " axes";
            entity.display_name = display_name();
            entity.frame_id     = robot_.links[i].name;
            entity.transform    = link_poses_[i].pose;
            entity.scale        = {0.15, 0.15, 0.15};
            entity.axes         = SceneAxes{0.15};
            entity.color        = {0.87f, 0.87f, 0.87f, 1.0f};   // of the label
            entity.text         = robot_.links[i].name;
            entity.properties.push_back({"source", "robot_model"});
            scene.add_entity(std::move(entity));
        }
    }

    if (show_joint_axes_)
    {
        for (const auto& joint : robot_.joints)
        {
            const auto link = link_index_.find(joint.child_link);
            if (joint.type == UrdfJointType::Fixed || link == link_index_.end())
                continue;
            SceneEntity entity;
            entity.type         = "marker";
            entity.label        = joint.name + " axis";
            entity.display_name = display_name();
            entity.frame_id     = joint.child_link;
            entity.transform    = link_poses_[link->second].pose;
            entity.color        = {1.0f, 0.85f, 0.0f, 0.8f};
            entity.properties.push_back({"joint", joint.name});

            const spectra::vec3 half  = joint.axis * 0.1;
            const auto          point = [](const spectra::vec3& p) -> spectra::ScenePointGpu
            { return {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)}; };
            ScenePolyline polyline;
            polyline.data   = make_scene_points({point(-half), point(half)});
            polyline.width  = 3.0f;
            entity.polyline = std::move(polyline);
            scene.add_entity(std::move(entity));
        }
    }
}

void RobotModelDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    const auto edit_name = [](const char* label, std::array<char, 256>& input, std::string& value)
    {
        ImGui::InputText(label, input.data(), input.size());
        if (!ImGui::IsItemDeactivatedAfterEdit() || value == input.data())
            return false;
        value = input.data();
        return true;
    };

    int source = static_cast<int>(source_);
    if (ImGui::Combo("Description", &source, "From the topic\0From a node parameter\0"))
    {
        source_ = static_cast<Source>(source);
        change_source();
    }
    if (source_ == Source::Parameter)
    {
        bool changed = edit_name("Node", node_input_, parameter_node_);
    #ifdef SPECTRA_USE_ROS2
        if (node_ && ImGui::BeginCombo("##nodes", "Choose a node..."))
        {
            auto names = node_->get_node_names();
            std::sort(names.begin(), names.end());
            for (const auto& name : names)
            {
                if (ImGui::Selectable(name.c_str(), name == parameter_node_))
                {
                    parameter_node_ = name;
                    fill_input(node_input_, name);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
    #endif
        changed = edit_name("Parameter", parameter_input_, parameter_name_) || changed;
        if (changed)
            change_source();
    }
    if (edit_name("Joint States", joint_topic_input_, joint_state_topic_))
    {
        joint_positions_.clear();
        joint_retry_.request();
    }
    edit_name("TF Prefix", prefix_input_, tf_prefix_);

    ImGui::Checkbox("Visuals", &show_visuals_);
    ImGui::SameLine();
    ImGui::Checkbox("Collisions", &show_collisions_);
    ImGui::SliderFloat("Alpha", &alpha_, 0.05f, 1.0f, "%.2f");
    ImGui::Checkbox("Frame Axes", &show_frame_axes_);
    ImGui::SameLine();
    ImGui::Checkbox("Joint Axes", &show_joint_axes_);

    bool reload = ImGui::Checkbox("Ignore COLLADA Up Axis", &ignore_up_axis_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Use the vertices of .dae files as they are, like RViz,\n"
                          "instead of turning the file's up axis to +Z.");
    if (ImGui::Button("Reload Meshes"))
    {
        if (meshes_ != nullptr)
            meshes_->clear();
        reload = true;
    }
    if (reload)
        build_parts();

    ImGui::TextWrapped("Status: %s", status_text_.c_str());
    if (!robot_.links.empty())
    {
        ImGui::Text("Links: %zu   Joints: %zu   Visuals: %zu   Collisions: %zu",
                    robot_.links.size(),
                    robot_.joints.size(),
                    visual_count(),
                    collision_count());
        draw_links_ui();
    }
    for (size_t i = 0; i < std::min(warnings_.size(), kMaxShownWarnings); ++i)
        ImGui::TextWrapped("- %s", warnings_[i].c_str());
    if (warnings_.size() > kMaxShownWarnings)
        ImGui::TextDisabled("and %zu more", warnings_.size() - kMaxShownWarnings);
#endif
}

void RobotModelDisplay::draw_links_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (link_poses_.size() != robot_.links.size() || !ImGui::TreeNode("Links"))
        return;

    std::vector<std::string> mesh_text(robot_.links.size());
    std::vector<bool>        mesh_failed(robot_.links.size(), false);
    for (const Part& part : parts_)
    {
        if (part.mesh_uri.empty() || !shown(part) || mesh_failed[part.link])
            continue;
        std::string& text = mesh_text[part.link];
        if (part.mesh_state == MeshState::Failed)
        {
            text                   = part.mesh->error();
            mesh_failed[part.link] = true;
        }
        else if (part.mesh_state == MeshState::Loading)
            text = "loading";
        else if (text.empty())
            text = "ok";
    }

    const auto& theme = spectra::ui::theme();
    if (ImGui::BeginTable(
            "links",
            3,
            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
            ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 10.0f)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Link");
        ImGui::TableSetupColumn("Pose");
        ImGui::TableSetupColumn("Mesh");
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(robot_.links.size()));
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                const auto i = static_cast<size_t>(row);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(robot_.links[i].name.c_str());
                ImGui::TableNextColumn();
                switch (link_poses_[i].source)
                {
                    case LinkPoseSource::Tf:
                        ImGui::TextUnformatted("TF");
                        break;
                    case LinkPoseSource::Joints:
                        ImGui::TextUnformatted("joints");
                        break;
                    case LinkPoseSource::Missing:
                        ImGui::TextColored(spectra::ui::to_imvec4(theme.warning), "no transform");
                        break;
                }
                ImGui::TableNextColumn();
                if (mesh_failed[i])
                    ImGui::TextColored(spectra::ui::to_imvec4(theme.error),
                                       "%s",
                                       mesh_text[i].c_str());
                else
                    ImGui::TextUnformatted(mesh_text[i].c_str());
                if (!mesh_text[i].empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", mesh_text[i].c_str());
            }
        }
        ImGui::EndTable();
    }
    ImGui::TreePop();
#endif
}

void RobotModelDisplay::set_topic(const std::string& topic)
{
    if (topic == topic_)
        return;
    topic_ = topic;
    change_source();
}

std::vector<std::string> RobotModelDisplay::playback_topics() const
{
    return {topic_, joint_state_topic_};
}

void RobotModelDisplay::ingest_playback_message(const std::string&       topic,
                                                const std::string&       type,
                                                std::span<const uint8_t> cdr)
{
#ifdef SPECTRA_USE_ROS2
    if (topic == topic_ && type == kStringType)
    {
        std_msgs::msg::String message;
        if (deserialize_cdr(cdr, message))
            set_robot_description(message.data);
    }
    else if (topic == joint_state_topic_ && type == kJointStateType)
    {
        sensor_msgs::msg::JointState message;
        if (deserialize_cdr(cdr, message))
            set_joint_positions(adapt_joint_state(message).positions);
    }
#else
    (void)topic;
    (void)type;
    (void)cdr;
#endif
}

void RobotModelDisplay::clear_playback()
{
    joint_positions_.clear();
    std::lock_guard<std::mutex> lock(inbox_->mutex);
    inbox_->joints.clear();
}

std::string RobotModelDisplay::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("source", source_ == Source::Topic ? "topic" : "parameter");
    out.set("node", parameter_node_);
    out.set("parameter", parameter_name_);
    out.set("joint_topic", joint_state_topic_);
    out.set("tf_prefix", tf_prefix_);
    out.set("show_visuals", show_visuals_);
    out.set("show_collision_shapes", show_collisions_);
    out.set("show_frame_axes", show_frame_axes_);
    out.set("show_joint_axes", show_joint_axes_);
    out.set("ignore_up_axis", ignore_up_axis_);
    out.set("alpha", alpha_);
    return out.text();
}

void RobotModelDisplay::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    // Sessions from before the topic source have no topic, and the session has
    // set an empty one.  They showed collision shapes only because there was nothing
    // else.
    std::string topic  = kDefaultTopic;
    const bool  recent = in.get("topic", topic);
    std::string source;
    if (in.get("source", source))
        source_ = source == "parameter" ? Source::Parameter : Source::Topic;
    in.get("node", parameter_node_);
    in.get("parameter", parameter_name_);
    in.get("joint_topic", joint_state_topic_);
    in.get("tf_prefix", tf_prefix_);
    in.get("show_visuals", show_visuals_);
    if (recent)
        in.get("show_collision_shapes", show_collisions_);
    in.get("show_frame_axes", show_frame_axes_);
    in.get("show_joint_axes", show_joint_axes_);
    in.get("ignore_up_axis", ignore_up_axis_);
    in.get("alpha", alpha_, 0.05f, 1.0f);

    fill_input(node_input_, parameter_node_);
    fill_input(parameter_input_, parameter_name_);
    fill_input(joint_topic_input_, joint_state_topic_);
    fill_input(prefix_input_, tf_prefix_);
    topic_ = topic;
    change_source();
    joint_retry_.request();
}

void RobotModelDisplay::set_robot_description(const std::string& xml)
{
    std::lock_guard<std::mutex> lock(inbox_->mutex);
    inbox_->description = xml;
}

void RobotModelDisplay::set_joint_positions(
    const std::unordered_map<std::string, double>& positions)
{
    std::lock_guard<std::mutex> lock(inbox_->mutex);
    for (const auto& [name, position] : positions)
        inbox_->joints[name] = position;
}

size_t RobotModelDisplay::visual_count() const
{
    return static_cast<size_t>(
        std::count_if(parts_.begin(), parts_.end(), [](const Part& p) { return !p.collision; }));
}

size_t RobotModelDisplay::collision_count() const
{
    return parts_.size() - visual_count();
}

spectra::Transform RobotModelDisplay::link_transform(const std::string& link_name) const
{
    const auto it = link_index_.find(link_name);
    return it != link_index_.end() && it->second < link_poses_.size() ? link_poses_[it->second].pose
                                                                      : spectra::Transform{};
}

std::optional<LinkPoseSource> RobotModelDisplay::link_pose_source(
    const std::string& link_name) const
{
    const auto it = link_index_.find(link_name);
    if (it == link_index_.end() || it->second >= link_poses_.size())
        return std::nullopt;
    return link_poses_[it->second].source;
}

void RobotModelDisplay::drop_source()
{
#ifdef SPECTRA_USE_ROS2
    description_sub_.reset();
    parameter_events_.reset();
    parameter_client_.reset();
    request_pending_ = false;
    next_request_    = {};
#endif
    source_status_.clear();
}

void RobotModelDisplay::change_source()
{
    drop_source();
    // Answers of the old source must not reach the new one.
    auto inbox = std::make_shared<Inbox>();
    {
        std::lock_guard<std::mutex> lock(inbox_->mutex);
        inbox->joints = std::move(inbox_->joints);
    }
    inbox_ = std::move(inbox);
    description_retry_.request();
    joint_retry_.request();   // its callback holds the old inbox
}

void RobotModelDisplay::ensure_description()
{
#ifdef SPECTRA_USE_ROS2
    // The description at hand stays valid when only the publisher's QoS changed.
    const bool refresh = node_ && description_sub_ && description_qos_.outdated(*node_, topic_);
    if (refresh)
        description_retry_.request();
    if (!description_retry_.due())
        return;
    description_sub_.reset();
    if (std::ranges::find(bag_topics_, std::pair{topic_, std::string(kStringType)})
        != bag_topics_.end())
    {
        source_status_ = "No " + topic_ + " in the bag up to here";
        return;
    }
    if (!node_ || !topic_discovery_ || topic_.empty())
    {
        source_status_ = topic_.empty() ? "No description topic chosen" : "";
        return;
    }
    const TopicInfo info = topic_discovery_->topic(topic_);
    if (info.name.empty() || info.types.empty())
    {
        source_status_ = "Waiting for topic " + topic_;
        return;
    }
    if (info.types.front() != kStringType)
    {
        source_status_ = "Incompatible topic type: " + info.types.front();
        return;
    }
    try
    {
        description_sub_ = node_->create_subscription<std_msgs::msg::String>(
            topic_,
            description_qos_.choose(*node_, topic_, 1),
            [inbox = inbox_](const std_msgs::msg::String::ConstSharedPtr msg)
            {
                std::lock_guard<std::mutex> lock(inbox->mutex);
                inbox->description = msg->data;
            });
        description_retry_.done();
        if (!refresh)
            source_status_ = "Subscribed to " + topic_ + ", no description received";
    }
    catch (const std::exception& ex)
    {
        source_status_ = ex.what();
    }
#endif
}

void RobotModelDisplay::ensure_parameter()
{
#ifdef SPECTRA_USE_ROS2
    if (!node_)
        return;
    const auto        now  = std::chrono::steady_clock::now();
    const std::string node = absolute_name(parameter_node_);

    if (now < next_request_)
        return;
    next_request_ = now + std::chrono::seconds(1);
    if (parameter_node_.empty() || parameter_name_.empty())
    {
        source_status_ = "Choose a node and a parameter";
        return;
    }

    try
    {
        // The value is asked for until it is there; after that the node says
        // when it changes.
        if (!parameter_events_)
        {
            parameter_events_ = node_->create_subscription<rcl_interfaces::msg::ParameterEvent>(
                "/parameter_events",
                rclcpp::ParameterEventsQoS(),
                [inbox = inbox_, node, name = parameter_name_](
                    const rcl_interfaces::msg::ParameterEvent::ConstSharedPtr event)
                {
                    if (event->node != node)
                        return;
                    for (const auto* list : {&event->new_parameters, &event->changed_parameters})
                    {
                        for (const auto& parameter : *list)
                        {
                            if (parameter.name != name || parameter.value.string_value.empty())
                                continue;
                            std::lock_guard<std::mutex> lock(inbox->mutex);
                            inbox->description = parameter.value.string_value;
                        }
                    }
                });
        }
        if (!description_xml_.empty() && source_status_.empty() && parameter_client_
            && !request_pending_)
            return;

        if (request_pending_)
        {
            // Asked a second ago: the node may be gone.  A new client forgets
            // the request.
            request_pending_ = false;
            parameter_client_.reset();
        }
        if (!parameter_client_)
            parameter_client_ =
                node_->create_client<rcl_interfaces::srv::GetParameters>(node + "/get_parameters");
        if (!parameter_client_->service_is_ready())
        {
            source_status_ = "Waiting for node " + node;
            return;
        }
        auto request   = std::make_shared<rcl_interfaces::srv::GetParameters::Request>();
        request->names = {parameter_name_};

        using Future = rclcpp::Client<rcl_interfaces::srv::GetParameters>::SharedFuture;
        parameter_client_->async_send_request(
            request,
            [inbox = inbox_, node, name = parameter_name_](Future future)
            {
                const auto                  response = future.get();
                std::lock_guard<std::mutex> lock(inbox->mutex);
                inbox->parameter_answered = true;
                inbox->parameter_error.clear();
                if (response->values.empty() || response->values.front().string_value.empty())
                    inbox->parameter_error = "Node " + node + " has no string parameter " + name;
                else
                    inbox->description = response->values.front().string_value;
            });
        request_pending_ = true;
        next_request_    = now + std::chrono::seconds(5);
        source_status_   = "Asking " + node + " for " + parameter_name_;
    }
    catch (const std::exception& ex)
    {
        source_status_ = ex.what();
    }
#endif
}

void RobotModelDisplay::ensure_joint_states()
{
#ifdef SPECTRA_USE_ROS2
    if (joint_node_ && joint_sub_ && joint_qos_.outdated(*joint_node_, joint_state_topic_))
        joint_retry_.request();
    if (!joint_retry_.due())
        return;
    joint_sub_.reset();
    if (!joint_node_ || !topic_discovery_ || joint_state_topic_.empty())
        return;
    const TopicInfo info = topic_discovery_->topic(joint_state_topic_);
    if (info.types.empty() || info.types.front() != kJointStateType)
        return;   // not there yet; TF alone is fine
    try
    {
        joint_sub_ = joint_node_->create_subscription<sensor_msgs::msg::JointState>(
            joint_state_topic_,
            joint_qos_.choose(*joint_node_, joint_state_topic_, 10),
            [inbox = inbox_](const sensor_msgs::msg::JointState::ConstSharedPtr msg)
            {
                const JointStateFrame       frame = adapt_joint_state(*msg);
                std::lock_guard<std::mutex> lock(inbox->mutex);
                for (const auto& [name, position] : frame.positions)
                    inbox->joints[name] = position;
            });
        joint_retry_.done();
    }
    catch (const std::exception&)
    {
        // An invalid name; it stays without joint states until it is changed.
        joint_retry_.done();
    }
#endif
}

}   // namespace spectra::adapters::ros2
