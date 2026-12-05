#include "ui/workspace/native_plugin_loader.hpp"

#include <algorithm>
#include <exception>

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

namespace
{
std::string exception_text(std::exception_ptr e)
{
    try
    {
        std::rethrow_exception(e);
    }
    catch (const std::exception& ex)
    {
        return ex.what();
    }
    catch (...)
    {
        return "unknown exception";
    }
}

// Runs @p fn, swallowing anything it throws (the plugin is being dropped).
template <typename Fn>
void call_quietly(const std::string& name, const char* what, Fn&& fn)
{
    try
    {
        fn();
    }
    catch (...)
    {
        SPECTRA_LOG_WARN("plugin",
                         "Native plugin '{}' threw from {}: {}",
                         name,
                         what,
                         exception_text(std::current_exception()));
    }
}
}   // namespace

template <typename Fn>
bool NativePluginLoader::call_or_drop(size_t index, Fn&& fn)
{
    try
    {
        fn(*plugins_[index].plugin);
        return true;
    }
    catch (...)
    {
        drop(index, exception_text(std::current_exception()));
        return false;
    }
}

void NativePluginLoader::drop(size_t index, const std::string& what)
{
    Loaded& p = plugins_[index];
    SPECTRA_LOG_WARN("plugin", "Native plugin '{}' failed, unloading it: {}", p.name, what);
    for (WindowHost* w : attached_)
        call_quietly(p.name, "detach_window", [&] { p.plugin->detach_window(*w); });
    call_quietly(p.name, "shutdown", [&] { p.plugin->shutdown(); });
    call_quietly(p.name, "its destructor", [&] { p.plugin.reset(); });
    if (p.status_index < status_.size())
    {
        status_[p.status_index].loaded = false;
        status_[p.status_index].reason = "plugin failed: " + what;
    }
    plugins_.erase(plugins_.begin() + static_cast<std::ptrdiff_t>(index));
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
                    NativePluginCreateResult created;
                    try
                    {
                        created = entry->create(host_);
                    }
                    catch (...)
                    {
                        created = {nullptr, exception_text(std::current_exception())};
                    }
                    if (!created.plugin)
                        st.reason = "plugin refused to start: "
                                    + (created.error.empty() ? std::string("no reason given")
                                                             : created.error);
                    else
                    {
                        plugins_.push_back(
                            {m.name, handle, std::move(created.plugin), status_.size()});
                        st.loaded = true;
                        // Windows attached before this plugin loaded get it too.
                        std::string failure;
                        for (WindowHost* w : attached_)
                        {
                            try
                            {
                                plugins_.back().plugin->attach_window(*w);
                            }
                            catch (...)
                            {
                                failure = exception_text(std::current_exception());
                                break;
                            }
                        }
                        if (!failure.empty())
                        {
                            // `st` is not in status_ yet: drop() leaves it alone.
                            drop(plugins_.size() - 1, failure);
                            st.loaded = false;
                            st.reason = "plugin failed: " + failure;
                        }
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
    for (size_t i = 0; i < plugins_.size();)
    {
        if (call_or_drop(i, [&](NativePlugin& plugin) { plugin.attach_window(window); }))
            ++i;
    }
}

void NativePluginLoader::detach_window(WindowHost& window)
{
    const auto it = std::find(attached_.begin(), attached_.end(), &window);
    if (it == attached_.end())
        return;
    for (auto& p : plugins_)
        call_quietly(p.name, "detach_window", [&] { p.plugin->detach_window(window); });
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
            call_quietly(p.name, "detach_window", [&] { p.plugin->detach_window(*w); });
        attached_.pop_back();
    }
    for (auto& p : plugins_)
        call_quietly(p.name, "shutdown", [&] { p.plugin->shutdown(); });
    // Destroy the plugin objects while their code is still mapped (it always
    // is: RTLD_NODELETE).
    for (auto& p : plugins_)
        call_quietly(p.name, "its destructor", [&] { p.plugin.reset(); });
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
