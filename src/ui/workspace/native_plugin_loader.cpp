#include "ui/workspace/native_plugin_loader.hpp"

#include <algorithm>
#include <exception>

#include "spectra/logger.hpp"
#include "ui/workspace/plugin_manifest.hpp"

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
constexpr const char* kDisabled = "disabled in the Plugins panel";
constexpr const char* kNotAdded = "off: check to add it to Spectra";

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
    if (p.enabled)
    {
        for (WindowHost* w : attached_)
            call_quietly(p.name, "detach_window", [&] { p.plugin->detach_window(*w); });
    }
    call_quietly(p.name, "shutdown", [&] { p.plugin->shutdown(); });
    call_quietly(p.name, "its destructor", [&] { p.plugin.reset(); });
    if (p.status_index < status_.size())
    {
        status_[p.status_index].loaded = false;
        status_[p.status_index].reason = "plugin failed: " + what;
        first_reason_[p.status_index]  = status_[p.status_index].reason;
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
        // Linked into this program already, and running or switched off (load_builtin).
        if (std::ranges::find(builtin_names_, m.name) != builtin_names_.end())
        {
            SPECTRA_LOG_INFO("plugin",
                             "Native plugin '{}' is built in: {} not loaded",
                             m.name,
                             m.manifest_path);
            continue;
        }
        NativePluginStatus st{m.name, m.manifest_path, {}, {}, false, true};
        st.reason = switched_off(m.name, m.opt_in);
        if (!st.reason.empty())
        {
            st.enabled = false;
            SPECTRA_LOG_INFO("plugin", "Native plugin '{}' not loaded: {}", m.name, st.reason);
            add_status(std::move(st));
            continue;
        }
        st.reason = native_plugin_rejection(m, host_.build_id(), env);
#ifdef __linux__
        if (st.reason.empty())
        {
            const std::string why = incomplete_library_reason(m.library_path());
            if (!why.empty())
                st.reason = "could not load: " + why;
        }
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
                        // add_status() below has the last word on this entry.
                        const std::string failure =
                            adopt(m.name, handle, std::move(created.plugin), status_slot(m.name));
                        st.loaded = failure.empty();
                        if (!failure.empty())
                            st.reason = "plugin failed: " + failure;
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
        add_status(std::move(st));
    }
}

std::string NativePluginLoader::switched_off(const std::string& name, bool opt_in) const
{
    const auto listed = [&](const std::vector<std::string>& names)
    { return std::ranges::find(names, name) != names.end(); };
    if (host_.launch_args(name) || (opt_in && all_opt_in_))
        return {};
    if (listed(disabled_names_))
        return kDisabled;
    return opt_in && !listed(enabled_names_) ? kNotAdded : "";
}

size_t NativePluginLoader::status_slot(const std::string& name) const
{
    const auto it = std::ranges::find_if(status_,
                                         [&](const NativePluginStatus& s)
                                         { return s.name == name && s.path.empty() && !s.loaded; });
    return static_cast<size_t>(it - status_.begin());
}

void NativePluginLoader::add_status(NativePluginStatus status)
{
    const size_t slot = status_slot(status.name);
    if (slot == status_.size())
    {
        status_.emplace_back();
        first_reason_.emplace_back();
    }
    first_reason_[slot] = status.reason;
    status_[slot]       = std::move(status);
}

std::string NativePluginLoader::adopt(std::string                   name,
                                      void*                         handle,
                                      std::unique_ptr<NativePlugin> plugin,
                                      size_t                        status_index)
{
    plugins_.push_back({std::move(name), handle, std::move(plugin), status_index});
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
        drop(plugins_.size() - 1, failure);
    return failure;
}

void NativePluginLoader::load_builtin(const std::vector<BuiltinNativePlugin>& plugins)
{
    for (const BuiltinNativePlugin& b : plugins)
    {
        if (!b.create || shut_down_)
            continue;
        const bool known = std::ranges::find(builtin_names_, b.name) != builtin_names_.end()
                           || std::ranges::find(plugins_, b.name, &Loaded::name) != plugins_.end();
        if (known)
            continue;
        NativePluginStatus st{b.name, {}, {}, {}, false, true};
        if (b.opt_in)
        {
            st.reason = switched_off(b.name, true);
            if (!st.reason.empty())
            {
                st.enabled = false;
                SPECTRA_LOG_INFO("plugin",
                                 "Built-in plugin '{}' not started: {}",
                                 b.name,
                                 st.reason);
                add_status(std::move(st));
                builtin_names_.push_back(b.name);
                continue;
            }
        }
        NativePluginCreateResult created;
        try
        {
            created = b.create(host_);
        }
        catch (...)
        {
            created = {nullptr, exception_text(std::current_exception())};
        }
        if (!created.plugin)
        {
            st.reason = "plugin refused to start: "
                        + (created.error.empty() ? std::string("no reason given") : created.error);
            SPECTRA_LOG_WARN("plugin", "Built-in plugin '{}': {}", b.name, st.reason);
        }
        else
        {
            const std::string failure = adopt(b.name,
                                              nullptr,
                                              std::move(created.plugin),
                                              b.opt_in ? status_slot(b.name) : kNoStatus);
            st.loaded                 = failure.empty();
            if (st.loaded)
            {
                builtin_names_.push_back(b.name);
                SPECTRA_LOG_INFO("plugin", "Built-in plugin '{}' started", b.name);
            }
            else
                st.reason = "plugin failed: " + failure;
        }
        if (b.opt_in)
            add_status(std::move(st));
    }
}

void NativePluginLoader::set_disabled_names(std::vector<std::string> names)
{
    disabled_names_ = std::move(names);
}

void NativePluginLoader::set_enabled_names(std::vector<std::string> names)
{
    enabled_names_ = std::move(names);
}

bool NativePluginLoader::request_enabled(const std::string& name, bool enabled)
{
    const bool known = std::any_of(status_.begin(),
                                   status_.end(),
                                   [&](const NativePluginStatus& s) { return s.name == name; });
    if (known)
        requested_.emplace_back(name, enabled);
    return known;
}

std::vector<std::pair<std::string, bool>> NativePluginLoader::apply_requested_switches()
{
    std::vector<std::pair<std::string, bool>> requested = std::move(requested_);
    requested_.clear();
    std::vector<std::pair<std::string, bool>> applied;
    for (auto& [name, enabled] : requested)
    {
        if (set_enabled(name, enabled))
            applied.emplace_back(std::move(name), enabled);
    }
    return applied;
}

bool NativePluginLoader::set_enabled(const std::string& name, bool enabled)
{
    const auto st = std::find_if(status_.begin(),
                                 status_.end(),
                                 [&](const NativePluginStatus& s) { return s.name == name; });
    if (st == status_.end())
        return false;
    const size_t index = static_cast<size_t>(st - status_.begin());
    st->enabled        = enabled;

    const auto p = std::find_if(plugins_.begin(),
                                plugins_.end(),
                                [&](const Loaded& l) { return l.status_index == index; });
    if (p == plugins_.end())
    {
        // Not running: the switch decides the next start.
        const bool was_disabled =
            first_reason_[index] == kDisabled || first_reason_[index] == kNotAdded;
        if (!enabled)
            st->reason = kDisabled;
        else
            st->reason =
                was_disabled ? "enabled: restart Spectra to load it" : first_reason_[index];
        return true;
    }
    if (p->enabled == enabled || shut_down_)
    {
        p->enabled = enabled;
        return true;
    }
    p->enabled = enabled;
    if (!enabled)
    {
        for (WindowHost* w : attached_)
            call_quietly(p->name, "detach_window", [&] { p->plugin->detach_window(*w); });
        st->reason = "disabled (fully unloaded on the next start)";
        SPECTRA_LOG_INFO("plugin", "Native plugin '{}' disabled", name);
        return true;
    }
    st->reason       = {};
    const size_t idx = static_cast<size_t>(p - plugins_.begin());
    for (WindowHost* w : attached_)
    {
        if (!call_or_drop(idx, [&](NativePlugin& plugin) { plugin.attach_window(*w); }))
            break;
    }
    SPECTRA_LOG_INFO("plugin", "Native plugin '{}' enabled", name);
    return true;
}

std::vector<NativePluginStatus> NativePluginLoader::status() const
{
    std::vector<NativePluginStatus> out = status_;
    for (const Loaded& p : plugins_)
    {
        if (p.status_index >= out.size())
            continue;
        try
        {
            out[p.status_index].problem = p.plugin->problem();
        }
        catch (...)
        {
            out[p.status_index].problem = exception_text(std::current_exception());
        }
    }
    return out;
}

void NativePluginLoader::attach_window(WindowHost& window)
{
    if (shut_down_ || std::find(attached_.begin(), attached_.end(), &window) != attached_.end())
        return;
    attached_.push_back(&window);
    for (size_t i = 0; i < plugins_.size();)
    {
        if (!plugins_[i].enabled
            || call_or_drop(i, [&](NativePlugin& plugin) { plugin.attach_window(window); }))
            ++i;
    }
}

void NativePluginLoader::detach_window(WindowHost& window)
{
    const auto it = std::find(attached_.begin(), attached_.end(), &window);
    if (it == attached_.end())
        return;
    for (auto& p : plugins_)
    {
        if (p.enabled)
            call_quietly(p.name, "detach_window", [&] { p.plugin->detach_window(window); });
    }
    attached_.erase(it);
}

std::unique_ptr<UlogBindingProvider> NativePluginLoader::log_fields(
    const ui::logs::LogBrowserPanel& logs)
{
    std::unique_ptr<UlogBindingProvider> out;
    for (size_t i = 0; i < plugins_.size() && !out;)
    {
        if (!plugins_[i].enabled
            || call_or_drop(i, [&](NativePlugin& plugin) { out = plugin.log_fields(logs); }))
            ++i;
    }
    return out;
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
        {
            if (p.enabled)
                call_quietly(p.name, "detach_window", [&] { p.plugin->detach_window(*w); });
        }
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
    {
        if (s.loaded && s.enabled && s.reason.empty())
            rows.push_back(s.name + " — loaded"
                           + (s.problem.empty() ? std::string() : ", but: " + s.problem));
        else
            rows.push_back(s.name + " — " + s.reason);
    }
    return rows;
}

}   // namespace spectra
