#include "ui/workspace/native_plugin_loader.hpp"

#include <algorithm>

#include "spectra/logger.hpp"

#ifdef __linux__
    #include <dlfcn.h>
#endif

namespace spectra
{

NativePluginLoader::NativePluginLoader(NativePluginHost& host) : host_(host) {}

NativePluginLoader::~NativePluginLoader()
{
    shutdown();
}

void NativePluginLoader::load_all(const std::vector<std::string>& dirs, const EnvLookup& env)
{
    load(discover_native_plugins(dirs), env);
}

void NativePluginLoader::load(const std::vector<NativePluginManifest>& manifests,
                              const EnvLookup&                         env)
{
    for (const auto& m : manifests)
    {
        NativePluginStatus st{m.name, m.manifest_path, {}, false};
        st.reason = native_plugin_rejection(m, host_.build_id(), env);
#ifdef __linux__
        if (st.reason.empty())
        {
            const std::string lib    = m.library_path();
            void*             handle = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
            if (!handle)
            {
                const char* err = dlerror();
                st.reason       = std::string("could not load: ") + (err ? err : lib);
            }
            else
            {
                auto entry_fn = reinterpret_cast<SpectraNativePluginEntryFn>(
                    dlsym(handle, kNativePluginEntrySymbol));
                const SpectraNativePluginEntry* entry = entry_fn ? entry_fn() : nullptr;
                if (!entry || !entry->create)
                    st.reason = "could not load: no spectra_native_plugin_entry in " + lib;
                else if (!entry->build_id || host_.build_id() != entry->build_id)
                    st.reason = "built for another Spectra build";
                else
                {
                    NativePluginCreateResult created = entry->create(host_);
                    if (!created.plugin)
                        st.reason = "plugin refused to start: "
                                    + (created.error.empty() ? std::string("no reason given")
                                                             : created.error);
                    else
                    {
                        plugins_.push_back({m.name, handle, std::move(created.plugin)});
                        st.loaded = true;
                        // Windows attached before this plugin loaded get it too.
                        for (WindowHost* w : attached_)
                            plugins_.back().plugin->attach_window(*w);
                    }
                }
                // No dlclose, even on failure: RTLD_NODELETE keeps the library
                // mapped, and its static destructors must not run mid-session.
            }
        }
#endif
        if (st.loaded)
            SPECTRA_LOG_INFO("plugin",
                             "Native plugin '{}' loaded from {}",
                             m.name,
                             m.library_path());
        else
            SPECTRA_LOG_INFO("plugin", "Native plugin '{}' not loaded: {}", m.name, st.reason);
        status_.push_back(std::move(st));
    }
}

void NativePluginLoader::attach_window(WindowHost& window)
{
    if (shut_down_ || std::find(attached_.begin(), attached_.end(), &window) != attached_.end())
        return;
    attached_.push_back(&window);
    for (auto& p : plugins_)
        p.plugin->attach_window(window);
}

void NativePluginLoader::detach_window(WindowHost& window)
{
    const auto it = std::find(attached_.begin(), attached_.end(), &window);
    if (it == attached_.end())
        return;
    for (auto& p : plugins_)
        p.plugin->detach_window(window);
    attached_.erase(it);
}

void NativePluginLoader::shutdown()
{
    if (shut_down_)
        return;
    shut_down_ = true;
    while (!attached_.empty())
    {
        WindowHost* w = attached_.back();
        for (auto& p : plugins_)
            p.plugin->detach_window(*w);
        attached_.pop_back();
    }
    for (auto& p : plugins_)
        p.plugin->shutdown();
    // Destroy the plugin objects while their code is still mapped (it always
    // is: RTLD_NODELETE).
    plugins_.clear();
}

std::vector<std::string> plugins_panel_native_rows(const std::vector<NativePluginStatus>& status)
{
    std::vector<std::string> rows;
    rows.reserve(status.size());
    for (const NativePluginStatus& s : status)
        rows.push_back(s.name + " — " + (s.loaded ? std::string("loaded") : s.reason));
    return rows;
}

}   // namespace spectra
