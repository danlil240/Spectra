#include "resources/ros_package_resolver.hpp"

#include <charconv>
#include <filesystem>
#include <system_error>

#ifdef SPECTRA_USE_ROS2
    // get_package_share_directory() is deprecated from Lyrical on; Humble lacks the
    // replacement.
    #if __has_include(<ament_index_cpp/get_package_share_path.hpp>)
        #include <ament_index_cpp/get_package_share_path.hpp>
        #define SPECTRA_AMENT_SHARE_PATH 1
    #else
        #include <ament_index_cpp/get_package_share_directory.hpp>
    #endif
#endif

namespace spectra::adapters::ros2
{

namespace
{
// %XX sequences of a file URI.
std::string decode_percent(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i)
    {
        unsigned char value = 0;
        if (text[i] == '%' && i + 2 < text.size())
        {
            const char* digits = text.data() + i + 1;
            const auto  parsed = std::from_chars(digits, digits + 2, value, 16);
            if (parsed.ec == std::errc{} && parsed.ptr == digits + 2 && value != 0)
            {
                out += static_cast<char>(value);
                i += 2;
                continue;
            }
        }
        out += text[i];
    }
    return out;
}

bool exists(const std::string& path)
{
    std::error_code ec;   // a name that is too long is an error, not "missing"
    return std::filesystem::exists(path, ec) && !ec;
}
}   // namespace

PackageResolveResult resolve_ros_resource_uri(const std::string& uri)
{
    PackageResolveResult result;
    if (uri.empty())
    {
        result.error = "Empty URI";
        return result;
    }

    if (uri.rfind("file://", 0) == 0)
    {
        result.path = decode_percent(uri.substr(7));
        result.ok   = exists(result.path);
        if (!result.ok)
            result.error = "File not found: " + result.path;
        return result;
    }

    if (uri.rfind("package://", 0) != 0)
    {
        if (const auto scheme = uri.find("://"); scheme != std::string::npos)
        {
            result.error = "Unsupported URI scheme '" + uri.substr(0, scheme)
                           + "' (package:// and file:// are supported)";
            return result;
        }
        result.path = uri;
        result.ok   = exists(result.path);
        if (!result.ok)
            result.error = "Path not found: " + uri;
        return result;
    }

#ifdef SPECTRA_USE_ROS2
    const std::string rest  = uri.substr(10);
    const auto        slash = rest.find('/');
    if (slash == std::string::npos)
    {
        result.error = "Invalid package URI (missing path): " + uri;
        return result;
    }

    const std::string package = rest.substr(0, slash);
    const std::string rel     = rest.substr(slash + 1);
    try
    {
    #ifdef SPECTRA_AMENT_SHARE_PATH
        const std::string share = ament_index_cpp::get_package_share_path(package).string();
    #else
        const std::string share = ament_index_cpp::get_package_share_directory(package);
    #endif
        result.path = (std::filesystem::path(share) / rel).string();
        result.ok   = exists(result.path);
        if (!result.ok)
            result.error = "Resolved path missing: " + result.path;
    }
    catch (const std::exception& ex)
    {
        result.error = std::string("Package lookup failed: ") + ex.what();
    }
#else
    result.error = "ROS2 not available";
#endif
    return result;
}

}   // namespace spectra::adapters::ros2
