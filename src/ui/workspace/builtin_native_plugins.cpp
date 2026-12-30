#include "ui/workspace/builtin_native_plugins.hpp"

#include <algorithm>
#include <utility>

namespace spectra
{

namespace
{
std::vector<BuiltinNativePlugin>& registry()
{
    static std::vector<BuiltinNativePlugin> plugins;
    return plugins;
}
}   // namespace

void register_builtin_native_plugin(std::string name,
                                    NativePluginCreateResult (*create)(NativePluginHost& host),
                                    bool opt_in)
{
    auto& plugins = registry();
    if (!create
        || std::any_of(plugins.begin(),
                       plugins.end(),
                       [&](const BuiltinNativePlugin& p) { return p.name == name; }))
        return;
    plugins.push_back({std::move(name), create, opt_in});
}

const std::vector<BuiltinNativePlugin>& builtin_native_plugins()
{
    return registry();
}

}   // namespace spectra
