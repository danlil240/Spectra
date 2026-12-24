#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "display_plugin.hpp"
#include "mesh/mesh_library.hpp"
#include "messages/joint_state_adapter.hpp"
#include "scene/scene_manager.hpp"
#include "display_qos.hpp"
#include "subscribe_retry.hpp"
#include "urdf/robot_kinematics.hpp"
#include "urdf/urdf_parser.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <rcl_interfaces/msg/parameter_event.hpp>
    #include <rcl_interfaces/srv/get_parameters.hpp>
    #include <rclcpp/rclcpp.hpp>
    #include <sensor_msgs/msg/joint_state.hpp>
    #include <std_msgs/msg/string.hpp>
#endif

namespace spectra::adapters::ros2
{

// The robot of a URDF.  The description comes from a std_msgs/String topic (the
// display's topic) or from a parameter of another node.  Links are placed by
// TF; those TF does not have follow from the joint states.
class RobotModelDisplay : public DisplayPlugin
{
   public:
    enum class Source
    {
        Topic,
        Parameter,
    };

    RobotModelDisplay();

    std::string type_id() const override { return "robot_model"; }
    std::string display_name() const override { return "Robot Model"; }
    std::string icon() const override { return "RM"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"std_msgs/msg/String"};
    }

    std::vector<std::string> playback_topics() const override;
    void                     ingest_playback_message(const std::string&       topic,
                                                     const std::string&       type,
                                                     std::span<const uint8_t> cdr) override;
    void                     clear_playback() override;
    // Several nodes may send the joints, each its own.
    int64_t playback_history_ns() const override { return 5'000'000'000; }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    // As if a description or joint states had arrived.
    void set_robot_description(const std::string& xml);
    void set_joint_positions(const std::unordered_map<std::string, double>& positions);

    Source                  source() const { return source_; }
    const RobotDescription& robot_description() const { return robot_; }
    size_t                  visual_count() const;
    size_t                  collision_count() const;

    // In the fixed frame, as of the last on_update().
    spectra::Transform            link_transform(const std::string& link_name) const;
    std::optional<LinkPoseSource> link_pose_source(const std::string& link_name) const;

   private:
    // What the ROS callbacks leave for the next on_update().  They hold on to
    // it themselves, so one that still runs while the display goes is harmless.
    struct Inbox
    {
        std::mutex                              mutex;
        std::optional<std::string>              description;
        std::unordered_map<std::string, double> joints;
        std::string                             parameter_error;
        bool                                    parameter_answered{false};
    };

    // One <visual> or <collision>.
    struct Part
    {
        size_t                           link{0};
        bool                             collision{false};
        spectra::Transform               origin{};
        spectra::Color                   color{};
        std::string                      joint;    // of the link, empty for a root
        std::shared_ptr<SceneEntity>     entity;   // kept between frames
        std::string                      mesh_uri;
        std::shared_ptr<const MeshAsset> mesh;
        MeshState                        mesh_state{MeshState::Loading};
    };

    void take_inbox();
    void apply_description(const std::string& xml);
    void build_parts();
    void update_meshes();
    void update_poses();
    void update_status();
    void draw_links_ui();
    void ensure_description();
    void ensure_parameter();
    void ensure_joint_states();
    void drop_source();
    // Subscriptions and settings changed: start over, keep the robot on screen.
    void change_source();
    bool shown(const Part& part) const { return part.collision ? show_collisions_ : show_visuals_; }

    std::shared_ptr<Inbox> inbox_{std::make_shared<Inbox>()};

    Source      source_{Source::Topic};
    std::string parameter_node_{"/robot_state_publisher"};
    std::string parameter_name_{"robot_description"};
    std::string joint_state_topic_{"/joint_states"};
    std::string tf_prefix_;
    bool        show_visuals_{true};
    bool        show_collisions_{false};
    bool        show_frame_axes_{false};
    bool        show_joint_axes_{false};
    bool        ignore_up_axis_{false};
    float       alpha_{1.0f};

    std::array<char, 256> node_input_{};
    std::array<char, 256> parameter_input_{};
    std::array<char, 256> joint_topic_input_{};
    std::array<char, 256> prefix_input_{};

    RobotDescription                        robot_;
    RobotKinematics                         kinematics_;
    std::unordered_map<std::string, size_t> link_index_;
    std::vector<LinkPose>                   link_poses_;   // one per link
    std::vector<Part>                       parts_;
    std::string                             description_xml_;   // the last one seen
    std::string                             parse_error_;
    std::vector<std::string>                warnings_;
    RobotKinematics::JointPositions         joint_positions_;

    SubscribeRetry description_retry_;
    SubscribeRetry joint_retry_;
    std::string    source_status_;   // why there is no description yet
    // Of the open bag: its description is used, not a live one.
    std::vector<std::pair<std::string, std::string>> bag_topics_;

#ifdef SPECTRA_USE_ROS2
    DisplayQos                                                           description_qos_;
    DisplayQos                                                           joint_qos_;
    rclcpp::Node::SharedPtr                                              node_;
    rclcpp::Node::SharedPtr                                              joint_node_;
    rclcpp::Subscription<std_msgs::msg::String>::SharedPtr               description_sub_;
    rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr        joint_sub_;
    rclcpp::Subscription<rcl_interfaces::msg::ParameterEvent>::SharedPtr parameter_events_;
    rclcpp::Client<rcl_interfaces::srv::GetParameters>::SharedPtr        parameter_client_;
    bool                                                                 request_pending_{false};
    std::chrono::steady_clock::time_point                                next_request_{};
#endif
};

}   // namespace spectra::adapters::ros2
