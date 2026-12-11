// Native plugins that throw.  Built twice: with MOCK_THROW_IN_CREATE its
// create() throws; without it, create() succeeds and every other call throws.

#include <memory>
#include <stdexcept>

#include "spectra/build_id.hpp"
#include "ui/workspace/native_plugin.hpp"

using namespace spectra;

namespace
{

class ThrowingPlugin final : public NativePlugin
{
   public:
    void attach_window(WindowHost&) override { throw std::runtime_error("attach failed"); }
    void detach_window(WindowHost&) override { throw std::runtime_error("detach failed"); }
    void shutdown() override { throw std::runtime_error("shutdown failed"); }
};

NativePluginCreateResult create(NativePluginHost&)
{
#ifdef MOCK_THROW_IN_CREATE
    throw std::runtime_error("no ROS 2 daemon");
#else
    return {std::make_unique<ThrowingPlugin>(), {}};
#endif
}

const SpectraNativePluginEntry kEntry{SPECTRA_BUILD_ID, &create};

}   // namespace

extern "C" SPECTRA_PLUGIN_API const SpectraNativePluginEntry* spectra_native_plugin_entry()
{
    return &kEntry;
}
