#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <spectra/math3d.hpp>

#include "urdf/urdf_parser.hpp"

namespace spectra::adapters::ros2
{

// Where the pose of a link comes from.
enum class LinkPoseSource : uint8_t
{
    Tf,        // the link's own frame
    Joints,    // the nearest link with a pose, and the joint positions from there
    Missing,   // the same, but a joint position or the base is unknown: zero is used
};

struct LinkPose
{
    spectra::Transform pose{};
    LinkPoseSource     source{LinkPoseSource::Missing};
};

// The link tree of a robot description.  Malformed descriptions are fine: a
// joint that closes a loop, gives a link a second parent or names an unknown
// link is ignored, and a robot in several pieces has several roots.
class RobotKinematics
{
   public:
    using JointPositions = std::unordered_map<std::string, double>;
    // The pose of a link's frame in the fixed frame, if TF has it.
    using TfLookup = std::function<std::optional<spectra::Transform>(const std::string& link)>;

    RobotKinematics() = default;
    explicit RobotKinematics(const RobotDescription& robot);

    // One pose per link, in the order of the description.  TF wins; links that
    // TF does not have are placed from the nearest ones it has through the
    // joints.  Without a tf lookup the roots are at the origin.
    std::vector<LinkPose> resolve(const JointPositions& positions, const TfLookup& tf) const;

    // Joints of the description that were left out of the tree.
    size_t ignored_joints() const { return ignored_joints_; }

   private:
    struct Node
    {
        size_t                   link{0};
        size_t                   parent{0};   // index in nodes_; itself for a root
        size_t                   root{0};
        std::optional<UrdfJoint> joint;
    };

    std::optional<double> joint_position(const UrdfJoint&      joint,
                                         const JointPositions& positions) const;

    std::vector<std::string>                   links_;
    std::vector<Node>                          nodes_;   // parents first
    std::unordered_map<std::string, UrdfMimic> mimics_;
    size_t                                     ignored_joints_{0};
};

// The pose of a joint's child link in the parent link.
spectra::Transform joint_transform(const UrdfJoint& joint, double position);

}   // namespace spectra::adapters::ros2
