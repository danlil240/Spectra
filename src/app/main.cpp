// spectra main — launches with the start page (no figure), or opens the
// files / layout given on the command line.
// Use the menu bar to create figures, load CSV, etc.
//
// Auto-attach: if a Spectra daemon is already running (e.g. a topic publisher
// spawned one), re-exec spectra-window so the user attaches to that daemon
// and immediately sees the published topics in the Topics panel.  Opt-out
// with SPECTRA_NO_DAEMON_DISCOVERY=1.

#include <spectra/app.hpp>
#include <spectra/logger.hpp>

#include "adapters/data_source_registry.hpp"
#include "app/program_main.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "ipc/transport.hpp"
#include "platform/win32_process.hpp"
#include "ui/app/app_native_plugin_host.hpp"
#include "ui/app/export_layout.hpp"
#include "ui/app/file_open_handlers.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/app/stdin_spool.hpp"
#include "ui/native_dialog_policy.hpp"
#include "ui/settings/settings_store.hpp"
#include "ui/workspace/builtin_native_plugins.hpp"
#include "ui/workspace/host_build_id.hpp"
#include "ui/workspace/native_plugin_loader.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"

#ifdef SPECTRA_WITH_PX4_PLUGIN
    #include "adapters/px4/px4_plugin.hpp"
#endif

#if __has_include(<spectra/version.hpp>)
    #include <spectra/version.hpp>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#ifndef _WIN32
    #include <unistd.h>
    #ifdef __APPLE__
        #include <mach-o/dyld.h>
    #endif
#endif

namespace
{

// Upper bound on how long the daemon probe waits for a WELCOME reply, so a
// wedged or foreign peer cannot hang startup.
constexpr int DAEMON_PROBE_TIMEOUT_MS = 500;

// Probe a Unix socket path: returns true only if a real multiproc daemon
// (spectra-backend) answers on it.  Other Spectra sockets share the
// spectra-*.sock naming — notably the InprocTopicServer of a running in-process
// `spectra` (WELCOME.mode == "inproc"), which only speaks the publisher subset
// of the protocol and can never drive a spectra-window agent.
//
// The probe identifies itself as a "publisher" so the daemon does not register
// it as a render agent; it declares no topics and disconnects right away.
bool socket_is_live_daemon(const std::string& path)
{
    auto conn = spectra::ipc::Client::connect(path);
    if (!conn || !conn->is_open())
        return false;
    conn->set_recv_timeout_ms(DAEMON_PROBE_TIMEOUT_MS);
    conn->set_stall_timeout_ms(DAEMON_PROBE_TIMEOUT_MS);

    spectra::ipc::HelloPayload hello;
    hello.protocol_major = spectra::ipc::PROTOCOL_MAJOR;
    hello.protocol_minor = spectra::ipc::PROTOCOL_MINOR;
    hello.agent_build    = "spectra-daemon-probe";
    hello.client_type    = "publisher";
    hello.capabilities   = spectra::ipc::CAPABILITY_FLATBUFFERS;

    spectra::ipc::Message m;
    m.header.type        = spectra::ipc::MessageType::HELLO;
    m.payload            = spectra::ipc::encode_hello(hello);
    m.header.payload_len = static_cast<uint32_t>(m.payload.size());
    if (!conn->send(m))
        return false;

    auto reply = conn->recv();
    if (!reply || reply->header.type != spectra::ipc::MessageType::WELCOME)
        return false;
    auto welcome = spectra::ipc::decode_welcome(reply->payload);
    if (!welcome)
        return false;
    return welcome->mode != "inproc";
}

// Find a live daemon `spectra-*.sock` in the runtime dir, newest first.
std::string discover_live_daemon_socket()
{
    for (const std::string& path : spectra::ipc::broker_sockets())
    {
        if (socket_is_live_daemon(path))
            return path;
    }
    return {};
}

#ifndef _WIN32
// Absolute path of the running executable, or "" if unknown.
std::string self_exe_path()
{
    #if defined(__linux__)
    char    buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0)
        return std::string(buf, static_cast<size_t>(n));
    #elif defined(__APPLE__)
    char     buf[4096] = {};
    uint32_t size      = sizeof(buf);
    if (::_NSGetExecutablePath(buf, &size) == 0)
        return std::string(buf);
    #endif
    return {};
}

// Find `spectra-window` next to our own binary or on $PATH.
std::string locate_spectra_window()
{
    std::string dir;
    std::string self = self_exe_path();
    if (!self.empty())
    {
        auto slash = self.rfind('/');
        if (slash != std::string::npos)
            dir = self.substr(0, slash + 1);
    }
    std::string candidate = dir + "spectra-window";
    if (::access(candidate.c_str(), X_OK) == 0)
        return candidate;
    return "spectra-window";   // fall back to PATH
}

#endif

// Becomes a spectra-window attached to the daemon at @p socket_path.  Returns
// only when that failed; the caller then goes on with the in-process app.
void become_window(const std::string& socket_path)
{
#ifdef _WIN32
    // There is no exec(): start it, wait for it and pass on its exit code.
    const std::string args[] = {"--socket", socket_path};
    if (const auto window = spectra::platform::start_program(
            spectra::platform::program_directory() / "spectra-window.exe",
            args))
        std::exit(spectra::platform::wait_for_exit(window));
    const std::string window_bin = "spectra-window.exe";
#else
    const std::string window_bin = locate_spectra_window();
    ::execlp(window_bin.c_str(),
             window_bin.c_str(),
             "--socket",
             socket_path.c_str(),
             static_cast<const char*>(nullptr));
    // execlp only returns on failure.
#endif
    SPECTRA_LOG_WARN("app",
                     "Failed to start {} for {} — continuing in-process",
                     window_bin,
                     socket_path);
}

// Policy:
//   - If the user already pointed us at a socket via $SPECTRA_SOCKET → attach
//     to it as a window agent.
//   - If a daemon is already running and listening on the standard runtime
//     dir → attach to it.
//   - Otherwise → stay in-process.  The in-process `InprocTopicServer` will
//     listen on <runtime dir>/spectra-<pid>.sock so publishers can still
//     find us, and the user sees the welcome screen.
void maybe_attach_to_running_daemon()
{
    if (const char* sock_env = std::getenv("SPECTRA_SOCKET"); sock_env && *sock_env)
    {
        // Explicit SPECTRA_SOCKET on an empty `spectra` launch: attach as a window
        // agent directly instead of letting App::run() exit immediately with 0 figures.
        SPECTRA_LOG_INFO("app", "Attaching to explicit SPECTRA_SOCKET={}", sock_env);
        become_window(sock_env);
        return;
    }

    const char* off = std::getenv("SPECTRA_NO_DAEMON_DISCOVERY");
    if (off && off[0] != '\0' && off[0] != '0')
        return;

    const std::string sock = discover_live_daemon_socket();
    if (sock.empty())
        return;
    SPECTRA_LOG_INFO("app", "Found running daemon at {}", sock);
    become_window(sock);
}

// Native plugins that could load into this process, from their manifests
// alone (the app loads them later, in App::run()).
std::vector<spectra::NativePluginManifest> loadable_native_plugins()
{
    std::vector<spectra::NativePluginManifest> out;
    const auto env = [](const char* name) -> const char* { return std::getenv(name); };
    for (auto& m : spectra::discover_native_plugins(spectra::native_plugin_search_dirs()))
    {
        if (spectra::native_plugin_rejection(m, spectra_host_build_id(), env).empty())
            out.push_back(std::move(m));
    }
    return out;
}

// Those of them that will load: not the ones switched off in the Plugins panel,
// unless Spectra is started for one (@p addon).
std::vector<spectra::NativePluginManifest> switched_on_native_plugins(const std::string& addon)
{
    std::vector<spectra::NativePluginManifest> out = loadable_native_plugins();
    spectra::ui::settings::SettingsStore       settings;
    settings.load();
    std::erase_if(out,
                  [&](const spectra::NativePluginManifest& m)
                  {
                      return !spectra::same_addon_name(m.name, addon)
                             && !spectra::native_plugin_switched_off(
                                     m.name,
                                     m.opt_in,
                                     settings.data().disabled_native_plugins,
                                     settings.data().enabled_native_plugins)
                                     .empty();
                  });
    return out;
}

// The add-ons for --export, which has no window: those that read more from a log than
// what is written in it.  They are loaded when the first log needs them.
class ExportAddons
{
   public:
    std::unique_ptr<spectra::UlogBindingProvider> log_fields(
        const spectra::ui::logs::LogBrowserPanel& logs)
    {
        if (!loaded_)
            load();
        return loader_.log_fields(logs);
    }

   private:
    void load()
    {
        loaded_ = true;
#ifdef SPECTRA_WITH_PX4_PLUGIN
        spectra::px4::register_px4_builtin_plugin();
#endif
        spectra::ui::settings::SettingsStore settings;
        settings.load();
        loader_.set_disabled_names(settings.data().disabled_native_plugins);
        // A layout made in spectra-px4 is exported with all its curves.
        loader_.use_all_opt_in();
        loader_.load_builtin(spectra::builtin_native_plugins());
        std::vector<spectra::NativePluginManifest> manifests = loadable_native_plugins();
        std::erase_if(manifests,
                      [](const spectra::NativePluginManifest& m) { return !m.log_fields; });
        loader_.load(manifests, [](const char* name) -> const char* { return std::getenv(name); });
    }

    spectra::logs::LogReaderRegistry log_readers_;
    spectra::DataSourceRegistry      data_sources_;
    spectra::FileOpenHandlers        file_handlers_;
    spectra::AppNativePluginHost     host_{log_readers_, data_sources_, file_handlers_, {}};
    spectra::NativePluginLoader      loader_{host_};
    bool                             loaded_ = false;
};

}   // namespace

SPECTRA_PROGRAM_MAIN(int argc, char* argv[])
{
    spectra::init_native_dialog_policy(argc, argv);

    const spectra::LaunchArgs args = spectra::parse_launch_args(argc, argv);
    if (!args.error.empty())
    {
        std::cerr << "spectra: " << args.error << "\n";
        return 2;
    }
    if (args.show_help)
    {
        std::cout << spectra::launch_usage();
        return 0;
    }
    if (args.show_version)
    {
#ifdef SPECTRA_VERSION_STRING
        std::cout << "spectra " << SPECTRA_VERSION_STRING << "\n";
#else
        std::cout << "spectra (version unknown)\n";
#endif
        return 0;
    }
    for (const std::string& w : args.warnings)
        std::cerr << "spectra: warning: " << w << "\n";

    std::string layout_path = args.layout;
    if (!layout_path.empty())
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(layout_path, ec))
        {
            std::cerr << "spectra: layout file not found: " << layout_path << "\n";
            return 1;
        }
    }

    if (!args.exports.empty())
    {
        // What goes wrong is said on stderr, once.
        spectra::setup_dual_logging(spectra::default_console_log_level(spectra::LogLevel::Critical),
                                    spectra::default_file_log_level());
        ExportAddons addons;
        return spectra::export_layout(args,
                                      std::cout,
                                      std::cerr,
                                      [&addons](const spectra::ui::logs::LogBrowserPanel& logs)
                                      { return addons.log_fields(logs); });
    }

#ifdef _WIN32
    // The taskbar shows the windows of an add-on apart from those of Spectra.
    if (!args.addon.empty())
        spectra::platform::set_taskbar_identity("Spectra." + args.addon);
#endif

    // Native plugins this process will load (manifests only, nothing opened
    // yet): they add file types and folders the command line accepts.
    const std::vector<spectra::NativePluginManifest> native_plugins =
        switched_on_native_plugins(args.addon);
    const spectra::NativeFileTypes native_types = spectra::native_file_types(native_plugins);

    if (!args.addon.empty())
    {
        bool found = std::any_of(native_plugins.begin(),
                                 native_plugins.end(),
                                 [&](const spectra::NativePluginManifest& m)
                                 { return spectra::same_addon_name(m.name, args.addon); });
#ifdef SPECTRA_WITH_PX4_PLUGIN
        found = found || spectra::same_addon_name(args.addon, spectra::px4::kPx4PluginName);
#endif
        if (!found)
        {
            const auto rejection = [](const spectra::NativePluginManifest& m)
            {
                const auto env = [](const char* name) -> const char* { return std::getenv(name); };
                return spectra::native_plugin_rejection(m, spectra_host_build_id(), env);
            };
            std::cerr << "spectra: "
                      << spectra::addon_unavailable_text(
                             args.addon,
                             spectra::discover_native_plugins(spectra::native_plugin_search_dirs()),
                             rejection)
                      << "\n";
            return 1;
        }
    }

    // Positional files open as if dropped on the window.  A missing or
    // unsupported one is still handed over, so the window says so in a toast
    // (started from a file manager or launcher, nobody reads stderr), and the
    // other files open as usual.
    spectra::LaunchFileRouting routing = spectra::route_launch_files(args.files, native_types);
    for (const std::string& w : routing.warnings)
        std::cerr << "spectra: warning: " << w << "\n";
    std::vector<std::string> open_files = std::move(routing.open);
    if (std::ranges::count(open_files, spectra::STDIN_ARGUMENT) > 0
        && !spectra::StdinSpool::is_piped())
    {
        std::cerr << "spectra: nothing is piped into spectra -, e.g. tail -f log.csv | "
                     "spectra -\n";
        return 2;
    }

    // If a publisher (or another tool) has already spawned a daemon, attach
    // to it transparently so its topics are immediately visible.
    spectra::setup_dual_logging(spectra::default_console_log_level(spectra::LogLevel::Info),
                                spectra::default_file_log_level());
    // Files and layouts are opened by this process (spectra-window cannot take
    // them yet), so stay in-process when any are given.
    // spectra-window loads only plugins that say so in their manifest: stay
    // in-process when another one is available.
    const auto in_process_only =
        std::find_if(native_plugins.begin(),
                     native_plugins.end(),
                     [](const spectra::NativePluginManifest& m) { return !m.window_agent; });
    if (in_process_only != native_plugins.end())
        SPECTRA_LOG_INFO("app",
                         "native plugin {} available: running in-process",
                         in_process_only->name);
    else if (layout_path.empty() && open_files.empty() && args.addon.empty())
        maybe_attach_to_running_daemon();
    else if (!layout_path.empty())
        SPECTRA_LOG_INFO("app", "Opening layout {} (in-process)", layout_path);

#ifdef SPECTRA_WITH_PX4_PLUGIN
    // The PX4 add-on (ULog flight-log view, live MAVLink), built in.
    spectra::px4::register_px4_builtin_plugin();
#endif

    spectra::AppConfig app_cfg;
    app_cfg.install_signal_handlers = true;   // Ctrl+C / SIGTERM → graceful shutdown
    app_cfg.load_plugins            = !args.no_plugins;
    app_cfg.remember_window         = true;
    app_cfg.check_for_updates       = true;
    app_cfg.open_layout             = layout_path;
    app_cfg.open_files              = std::move(open_files);
    if (!args.addon.empty())
    {
        app_cfg.addon_args = args.addon_args;
        app_cfg.addon_args.insert(app_cfg.addon_args.begin(), args.addon);
    }
    spectra::App app(app_cfg);
    if (!app.ok())
        return 1;
    // No figures created → build_empty_ui() renders the welcome screen
    app.run();
    return app.window_failed() ? 1 : 0;
}
