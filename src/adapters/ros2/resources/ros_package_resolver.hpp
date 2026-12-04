#pragma once

#include <string>

namespace spectra::adapters::ros2
{

struct PackageResolveResult
{
    bool        ok{false};
    std::string path;
    std::string error;
};

// Resolve package://pkg/path (below the package's share directory), file:// URIs and
// plain paths.  Other schemes are refused: nothing is fetched.
PackageResolveResult resolve_ros_resource_uri(const std::string& uri);

}   // namespace spectra::adapters::ros2
