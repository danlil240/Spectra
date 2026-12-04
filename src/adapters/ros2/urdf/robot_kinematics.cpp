#include "urdf/robot_kinematics.hpp"

#include <cmath>

namespace spectra::adapters::ros2
{

RobotKinematics::RobotKinematics(const RobotDescription& robot)
{
    std::unordered_map<std::string, size_t> index_of;
    for (const auto& link : robot.links)
    {
        index_of.emplace(link.name, links_.size());
        links_.push_back(link.name);
    }

    // The first joint of a link is the one that counts.
    constexpr size_t                 kNone = static_cast<size_t>(-1);
    std::vector<size_t>              parent_joint(links_.size(), kNone);
    std::vector<std::vector<size_t>> child_joints(links_.size());
    for (size_t j = 0; j < robot.joints.size(); ++j)
    {
        const UrdfJoint& joint = robot.joints[j];
        if (joint.mimic)
            mimics_.emplace(joint.name, *joint.mimic);
        const auto parent = index_of.find(joint.parent_link);
        const auto child  = index_of.find(joint.child_link);
        if (parent == index_of.end() || child == index_of.end()
            || parent_joint[child->second] != kNone)
        {
            ++ignored_joints_;
            continue;
        }
        parent_joint[child->second] = j;
        child_joints[parent->second].push_back(j);
    }

    std::vector<bool> placed(links_.size(), false);
    const auto        add_tree = [&](size_t root_link)
    {
        const size_t root = nodes_.size();
        nodes_.push_back({root_link, root, root, std::nullopt});
        placed[root_link] = true;
        for (size_t n = root; n < nodes_.size(); ++n)
        {
            const std::vector<size_t>& joints = child_joints[nodes_[n].link];
            for (const size_t j : joints)
            {
                const size_t link = index_of.at(robot.joints[j].child_link);
                if (placed[link])
                {
                    ++ignored_joints_;
                    continue;
                }
                placed[link] = true;
                nodes_.push_back({link, n, root, robot.joints[j]});
            }
        }
    };
    for (size_t link = 0; link < links_.size(); ++link)
    {
        if (parent_joint[link] == kNone)
            add_tree(link);
    }
    for (size_t link = 0; link < links_.size(); ++link)   // loops without a root
    {
        if (!placed[link])
            add_tree(link);
    }
}

std::optional<double> RobotKinematics::joint_position(const UrdfJoint&      joint,
                                                      const JointPositions& positions) const
{
    std::string name   = joint.name;
    double      factor = 1.0;
    double      offset = 0.0;
    for (int depth = 0; depth < 8; ++depth)   // a mimic may follow another one
    {
        if (const auto it = positions.find(name); it != positions.end())
        {
            const double position = factor * it->second + offset;
            return std::isfinite(position) ? std::optional(position) : std::nullopt;
        }
        const auto mimic = mimics_.find(name);
        if (mimic == mimics_.end())
            return std::nullopt;
        offset += factor * mimic->second.offset;
        factor *= mimic->second.multiplier;
        name = mimic->second.joint;
    }
    return std::nullopt;
}

std::vector<LinkPose> RobotKinematics::resolve(const JointPositions& positions,
                                               const TfLookup&       tf) const
{
    struct Step
    {
        spectra::Transform transform{};
        bool               known{true};
    };
    std::vector<Step>                              steps(nodes_.size());
    std::vector<std::optional<spectra::Transform>> from_tf(nodes_.size());
    std::vector<spectra::Transform>                from_root(nodes_.size());
    std::vector<bool>                              known_from_root(nodes_.size(), true);
    // Per root: its pose, found through the first link below it that TF has.
    std::vector<std::optional<LinkPose>> roots(nodes_.size());

    for (size_t n = 0; n < nodes_.size(); ++n)
    {
        const Node& node = nodes_[n];
        if (node.joint)
        {
            const bool moves = node.joint->type == UrdfJointType::Revolute
                               || node.joint->type == UrdfJointType::Continuous
                               || node.joint->type == UrdfJointType::Prismatic;
            const auto position = moves ? joint_position(*node.joint, positions) : std::nullopt;
            steps[n].transform  = joint_transform(*node.joint, position.value_or(0.0));
            steps[n].known =
                position.has_value() || (!moves && node.joint->type == UrdfJointType::Fixed);
            from_root[n]       = from_root[node.parent].compose(steps[n].transform);
            known_from_root[n] = known_from_root[node.parent] && steps[n].known;
        }
        if (tf)
            from_tf[n] = tf(links_[node.link]);
        if (from_tf[n] && !roots[node.root])
            roots[node.root] =
                LinkPose{from_tf[n]->compose(from_root[n].inverse()),
                         known_from_root[n] ? LinkPoseSource::Joints : LinkPoseSource::Missing};
    }

    std::vector<LinkPose> poses(links_.size());
    for (size_t n = 0; n < nodes_.size(); ++n)
    {
        const Node& node = nodes_[n];
        LinkPose&   out  = poses[node.link];
        if (from_tf[n])
        {
            out = {*from_tf[n], LinkPoseSource::Tf};
        }
        else if (!node.joint)
        {
            out = roots[n].value_or(
                LinkPose{{}, tf ? LinkPoseSource::Missing : LinkPoseSource::Joints});
        }
        else
        {
            const LinkPose& parent = poses[nodes_[node.parent].link];
            out.pose               = parent.pose.compose(steps[n].transform);
            out.source             = steps[n].known && parent.source != LinkPoseSource::Missing
                                         ? LinkPoseSource::Joints
                                         : LinkPoseSource::Missing;
        }
    }
    return poses;
}

spectra::Transform joint_transform(const UrdfJoint& joint, double position)
{
    spectra::Transform result = joint.origin;
    switch (joint.type)
    {
        case UrdfJointType::Revolute:
        case UrdfJointType::Continuous:
            result.rotation =
                spectra::quat_mul(result.rotation,
                                  spectra::quat_from_axis_angle(joint.axis, position));
            break;
        case UrdfJointType::Prismatic:
            result.translation = result.transform_point(joint.axis * position);
            break;
        case UrdfJointType::Fixed:
        case UrdfJointType::Floating:
        case UrdfJointType::Planar:
        case UrdfJointType::Unknown:
            break;
    }
    return result;
}

}   // namespace spectra::adapters::ros2
