#pragma once

#include <optional>
#include <string>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/math3d.hpp>

namespace spectra::adapters::ros2
{

enum class UrdfGeometryType
{
    Box,
    Cylinder,
    Sphere,
    Mesh,
    Unsupported,
};

struct UrdfGeometry
{
    UrdfGeometryType type{UrdfGeometryType::Unsupported};
    spectra::vec3    box_size{0.0, 0.0, 0.0};
    double           radius{0.0};
    double           length{0.0};
    std::string      mesh_filename;   // a URI or a path
    spectra::vec3    mesh_scale{1.0, 1.0, 1.0};
};

// A <visual> or a <collision>.
struct UrdfShape
{
    std::string                   name;
    spectra::Transform            origin{};
    UrdfGeometry                  geometry;
    std::string                   material;   // visuals only
    std::optional<spectra::Color> color;
};

struct UrdfLink
{
    std::string            name;
    std::vector<UrdfShape> visuals;
    std::vector<UrdfShape> collisions;
};

enum class UrdfJointType
{
    Fixed,
    Revolute,
    Prismatic,
    Continuous,
    Floating,
    Planar,
    Unknown,
};

struct UrdfJointLimit
{
    bool   has_position_limits{false};
    double lower{0.0};
    double upper{0.0};
    double effort{0.0};
    double velocity{0.0};
};

// This joint is at multiplier * (position of `joint`) + offset.
struct UrdfMimic
{
    std::string joint;
    double      multiplier{1.0};
    double      offset{0.0};
};

struct UrdfJoint
{
    std::string        name;
    UrdfJointType      type{UrdfJointType::Unknown};
    std::string        parent_link;
    std::string        child_link;
    spectra::Transform origin{};
    spectra::vec3      axis{1.0, 0.0, 0.0};
    UrdfJointLimit     limits;

    std::optional<UrdfMimic> mimic;
};

struct RobotDescription
{
    std::string            name;
    std::vector<UrdfLink>  links;
    std::vector<UrdfJoint> joints;

    const UrdfLink*  find_link(const std::string& link_name) const;
    const UrdfJoint* find_joint(const std::string& joint_name) const;
};

struct UrdfParseResult
{
    bool                     ok{false};
    RobotDescription         robot;
    std::string              error;
    std::vector<std::string> warnings;

    explicit operator bool() const { return ok; }
};

class UrdfParser
{
   public:
    // Larger descriptions are refused.
    static constexpr size_t kMaxBytes = size_t{16} << 20;
    static constexpr size_t kMaxLinks = 10'000;

    static UrdfParseResult parse_string(const std::string& xml);
    static UrdfParseResult parse_file(const std::string& path);
};

}   // namespace spectra::adapters::ros2
