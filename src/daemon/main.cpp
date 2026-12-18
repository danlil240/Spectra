#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#if __has_include(<spectra/version.hpp>)
    #include <spectra/version.hpp>
#endif

#include "../ipc/message.hpp"
#include "../ipc/transport.hpp"
#include "agent_message_handler.hpp"
#include "bridges/topic_ingest.hpp"
#include "bridges/udp_json_bridge.hpp"
#include "daemon_server.hpp"
#include "heartbeat_monitor.hpp"
#include "python_message_handler.hpp"
#include "topic_message_handler.hpp"
#include "topic_registry.hpp"

#ifdef _WIN32
    #include <process.h>
    #define getpid _getpid
#else
    #include <cerrno>
    #include <poll.h>
    #include <sys/wait.h>
    #include <unistd.h>
    #ifdef __APPLE__
        #include <mach-o/dyld.h>
    #endif
#endif

namespace
{

std::atomic<bool> g_running{true};

void signal_handler(int /*sig*/)
{
    g_running.store(false, std::memory_order_relaxed);
}

#ifndef _WIN32
std::string self_executable_path()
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

// Resolve the path to the spectra-window agent binary.
// Looks next to our own executable (/proc/self/exe / _NSGetExecutablePath) first,
// then next to argv[0], and finally falls back to PATH (resolved via posix_spawnp).
std::string resolve_agent_path(const char* argv0)
{
    auto try_sibling = [](const std::string& exe) -> std::string
    {
        const auto slash = exe.rfind('/');
        if (slash == std::string::npos)
            return {};
        std::string candidate = exe.substr(0, slash + 1) + "spectra-window";
        if (::access(candidate.c_str(), X_OK) == 0)
            return candidate;
        return {};
    };

    if (const std::string self = self_executable_path(); !self.empty())
    {
        if (auto sibling = try_sibling(self); !sibling.empty())
            return sibling;
    }
    if (argv0)
    {
        if (auto sibling = try_sibling(argv0); !sibling.empty())
            return sibling;
    }
    // Fallback: search $PATH via posix_spawnp
    return "spectra-window";
}
#endif

}   // namespace

int main(int argc, char* argv[])
{
    using namespace spectra::daemon;
    using spectra::ipc::MessageType;

    // Handle --version and --help before anything else
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-v") == 0)
        {
#ifdef SPECTRA_VERSION_STRING
            std::cout << "spectra-backend " << SPECTRA_VERSION_STRING << "\n";
#else
            std::cout << "spectra-backend (version unknown)\n";
#endif
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0)
        {
            std::cout << "Usage: spectra-backend [OPTIONS]\n"
                      << "\n"
                      << "Options:\n"
                      << "  --socket <path>  Unix socket path to listen on\n"
                      << "  --idle-exit      Exit when no UI/source/publisher clients remain\n"
                      << "  --udp-bridge [HOST:]PORT\n"
                      << "                   Publish UDP JSON/CSV datagrams as topics\n"
                      << "                   (default host 127.0.0.1; env SPECTRA_UDP_BRIDGE)\n"
                      << "  --udp-bridge-prefix NAME\n"
                      << "                   Topic name prefix for the UDP bridge (default udp;\n"
                      << "                   env SPECTRA_UDP_BRIDGE_PREFIX)\n"
                      << "  --version, -v    Print version and exit\n"
                      << "  --help, -h       Show this help\n";
            return 0;
        }
    }

#ifdef _WIN32
    std::cerr << "[spectra-backend] Unix domain socket daemon not supported on Windows\n";
    return 1;
#else
    // Parse optional --socket <path> argument
    std::string socket_path;
    bool        idle_exit = false;
    // UDP bridge: env first, command line overrides.
    std::string udp_bridge_spec;
    std::string udp_bridge_prefix;
    if (const char* env = std::getenv("SPECTRA_UDP_BRIDGE"); env && env[0] != '\0')
        udp_bridge_spec = env;
    if (const char* env = std::getenv("SPECTRA_UDP_BRIDGE_PREFIX"); env && env[0] != '\0')
        udp_bridge_prefix = env;
    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];
        if (arg == "--socket")
        {
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
            {
                std::cerr << "[spectra-backend] --socket requires a path argument\n";
                return 2;
            }
            socket_path = argv[++i];
        }
        else if (arg == "--idle-exit")
        {
            idle_exit = true;
        }
        else if (arg == "--udp-bridge")
        {
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
            {
                std::cerr << "[spectra-backend] --udp-bridge requires a [HOST:]PORT argument\n";
                return 2;
            }
            udp_bridge_spec = argv[++i];
        }
        else if (arg == "--udp-bridge-prefix")
        {
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
            {
                std::cerr << "[spectra-backend] --udp-bridge-prefix requires a NAME argument\n";
                return 2;
            }
            udp_bridge_prefix = argv[++i];
        }
        else
        {
            std::cerr << "[spectra-backend] Unknown option: " << arg
                      << " (see spectra-backend --help)\n";
            return 2;
        }
    }
    if (socket_path.empty())
        socket_path = spectra::ipc::default_socket_path();

    std::string agent_path = resolve_agent_path(argv[0]);

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);
    std::signal(SIGPIPE, SIG_IGN);

    std::cerr << "[spectra-backend] Starting daemon, socket: " << socket_path << "\n";
    std::cerr << "[spectra-backend] Agent binary: " << agent_path << "\n";

    // --- Start UDS listener ---
    spectra::ipc::Server server;
    if (!server.listen(socket_path))
    {
        std::cerr << "[spectra-backend] Failed to listen on " << socket_path << "\n";
        return 1;
    }

    SessionGraph   graph;
    FigureModel    fig_model;
    ProcessManager proc_mgr;
    proc_mgr.set_agent_path(agent_path);
    proc_mgr.set_socket_path(socket_path);

    std::vector<ClientSlot> clients;
    HeartbeatMonitor        heartbeat;
    TopicRegistry           topics;
    uint64_t                next_client_id = 1;

    SetDataChunkAssembler set_data_chunks;
    PublishPacer          pacer;
    DaemonContext         ctx{graph,
                      fig_model,
                      proc_mgr,
                      clients,
                      g_running,
                      topics,
                      idle_exit,
                      &set_data_chunks,
                              {},
                      &pacer};

    bool had_agents = false;

    // --- Topic bridges (UDP JSON/CSV) ---
    // Bridge threads only push into ingest_queue; this loop drains it, so the
    // FigureModel and client connections stay single-threaded.
    TopicIngestQueue               ingest_queue;
    std::unique_ptr<UdpJsonBridge> udp_bridge;
    const uint64_t                 udp_bridge_owner = BRIDGE_OWNER_ID_BASE + 1;
    if (!udp_bridge_spec.empty())
    {
        UdpBridgeConfig cfg;
        std::string     err;
        if (!udp_bridge_prefix.empty())
            cfg.prefix = udp_bridge_prefix;
        if (!parse_udp_bridge_spec(udp_bridge_spec, cfg, &err))
        {
            std::cerr << "[spectra-backend] UDP bridge disabled: " << err << "\n";
        }
        else
        {
            udp_bridge = std::make_unique<UdpJsonBridge>(cfg);
            if (udp_bridge->start(ingest_queue, udp_bridge_owner, &err))
            {
                std::cerr << "[spectra-backend] UDP bridge listening: " << udp_bridge->describe()
                          << "\n";
                if (!is_loopback_address(cfg.bind_address))
                    std::cerr << "[spectra-backend] WARNING: UDP bridge is reachable from the "
                                 "network and unauthenticated\n";
            }
            else
            {
                std::cerr << "[spectra-backend] UDP bridge failed to start: " << err << "\n";
                udp_bridge.reset();
            }
        }
    }

    std::cerr << "[spectra-backend] Listening for connections...\n";

    // --- Poll-based multiplexed event loop ---
    // poll() watches the listen fd + all client fds simultaneously so we never
    // block waiting for a new connection while existing clients have data.
    while (g_running.load(std::memory_order_relaxed))
    {
        // Build pollfd array: [0] = listen socket, [1..N] = client sockets
        std::vector<struct pollfd> pfds;
        pfds.reserve(1 + clients.size());
        pfds.push_back({server.listen_fd(), POLLIN, 0});
        for (auto& c : clients)
            pfds.push_back({c.conn ? c.conn->fd() : -1, POLLIN, 0});

        // Wake immediately on socket activity; avoid spinning at 1,000 Hz when idle.
        // Wake in time for a client change that waits for the windows.
        int       poll_timeout_ms = udp_bridge ? 5 : 100;
        const int waiting_ms      = publish_timeout_ms(ctx);
        if (waiting_ms >= 0)
            poll_timeout_ms = std::min(poll_timeout_ms, waiting_ms);
        int poll_ret = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), poll_timeout_ms);

        if (poll_ret < 0)
        {
            if (errno == EINTR)
                continue;
            std::cerr << "[spectra-backend] poll() error\n";
            break;
        }

        // Accept new connections
        if (pfds[0].revents & POLLIN)
        {
            auto new_conn = server.try_accept();
            if (new_conn)
            {
                std::cerr << "[spectra-backend] New connection (fd=" << new_conn->fd() << ")\n";
                ClientSlot slot;
                slot.conn      = std::move(new_conn);
                slot.client_id = next_client_id++;
                clients.push_back(std::move(slot));
            }
        }

        // poll() results keyed by fd. Erasing a slot below shifts every later
        // client in `clients`, so a positional lookup into pfds would test a
        // client against its neighbour's revents and could block in recv().
        // Clients accepted after poll() have no entry and are polled next time.
        std::unordered_map<int, short> revents_by_fd;
        revents_by_fd.reserve(pfds.size());
        for (size_t i = 1; i < pfds.size(); ++i)
        {
            if (pfds[i].fd >= 0)
                revents_by_fd[pfds[i].fd] = pfds[i].revents;
        }

        // Process messages from all connected clients
        for (auto it = clients.begin(); it != clients.end();)
        {
            if (!it->conn || !it->conn->is_open())
            {
                // Connection closed — remove agent
                if (it->window_id != spectra::ipc::INVALID_WINDOW)
                {
                    std::cerr << "[spectra-backend] Agent disconnected (window=" << it->window_id
                              << ")\n";
                }
                release_client_slot(ctx, *it, "agent_disconnected");
                it = clients.erase(it);
                continue;
            }

            // Only recv() when poll() says data is ready for this client's fd
            auto rev_it   = revents_by_fd.find(it->conn->fd());
            bool has_data = rev_it != revents_by_fd.end() && (rev_it->second & POLLIN) != 0;
            if (!has_data)
            {
                ++it;
                continue;
            }

            auto msg_opt = it->conn->recv();
            if (!msg_opt)
            {
                // Connection closed or error
                if (it->is_source_client)
                {
                    if (idle_exit)
                    {
                        std::cerr << "[spectra-backend] Source app disconnected — shutting down\n";
                        for (auto& entry : proc_mgr.all_processes())
                            ::kill(entry.pid, SIGTERM);
                        g_running.store(false, std::memory_order_relaxed);
                        it = clients.erase(it);
                        break;
                    }
                    std::cerr << "[spectra-backend] Source app disconnected — keeping shared "
                                 "daemon alive\n";
                    it->conn->close();
                    release_client_slot(ctx, *it, "source_disconnected");
                    it = clients.erase(it);
                    continue;
                }
                if (it->window_id != spectra::ipc::INVALID_WINDOW)
                {
                    std::cerr << "[spectra-backend] Agent lost (window=" << it->window_id << ")\n";
                }
                // Close our end so a release-triggered broadcast skips this slot.
                it->conn->close();
                release_client_slot(ctx, *it, "agent_lost");
                it = clients.erase(it);
                continue;
            }

            auto&        msg    = *msg_opt;
            HandleResult result = HandleResult::Continue;

            // A client's change may reach the windows later; any other
            // message first sends what waits.
            std::optional<PublishScope> publish_scope;
            publish_scope.emplace(ctx, msg.header.type);
            switch (msg.header.type)
            {
                // ─── Agent / app messages ───────────────────────────────────
                case MessageType::HELLO:
                    result = handle_hello(ctx, *it, msg);
                    break;
                case MessageType::EVT_HEARTBEAT:
                    result = handle_heartbeat(ctx, *it, msg);
                    break;
                case MessageType::REQ_CREATE_WINDOW:
                    result = handle_req_create_window(ctx, *it, msg);
                    break;
                case MessageType::REQ_CLOSE_WINDOW:
                    result = handle_req_close_window(ctx, *it, msg);
                    break;
                case MessageType::REQ_DETACH_FIGURE:
                    result = handle_req_detach_figure(ctx, *it, msg);
                    break;
                case MessageType::EVT_WINDOW:
                    result = handle_evt_window(ctx, *it, msg);
                    break;
                case MessageType::EVT_INPUT:
                    result = handle_evt_input(ctx, *it, msg);
                    break;
                case MessageType::STATE_SNAPSHOT:
                    result = handle_state_snapshot(ctx, *it, msg);
                    break;
                case MessageType::STATE_DIFF:
                    result = handle_state_diff(ctx, *it, msg);
                    break;
                case MessageType::STATE_DOCUMENT:
                case MessageType::STATE_SAMPLES:
                case MessageType::STATE_DOCUMENT_END:
                    result = handle_document_message(ctx, *it, msg);
                    break;
                case MessageType::ACK_STATE:
                    break;

                // ─── Python request messages ────────────────────────────────
                case MessageType::REQ_CREATE_FIGURE:
                    result = handle_req_create_figure(ctx, *it, msg);
                    break;
                case MessageType::REQ_CREATE_AXES:
                    result = handle_req_create_axes(ctx, *it, msg);
                    break;
                case MessageType::REQ_ADD_SERIES:
                    result = handle_req_add_series(ctx, *it, msg);
                    break;
                case MessageType::REQ_SET_DATA:
                    result = handle_req_set_data(ctx, *it, msg);
                    break;
                case MessageType::REQ_UPDATE_PROPERTY:
                    result = handle_req_update_property(ctx, *it, msg);
                    break;
                case MessageType::REQ_SHOW:
                    result = handle_req_show(ctx, *it, msg);
                    break;
                case MessageType::REQ_APPEND_DATA:
                    result = handle_req_append_data(ctx, *it, msg);
                    break;
                case MessageType::REQ_REMOVE_SERIES:
                    result = handle_req_remove_series(ctx, *it, msg);
                    break;
                case MessageType::REQ_CLOSE_FIGURE:
                    result = handle_req_close_figure(ctx, *it, msg);
                    break;
                case MessageType::REQ_UPDATE_BATCH:
                    result = handle_req_update_batch(ctx, *it, msg);
                    break;
                case MessageType::REQ_SET_PROPERTIES:
                    result = handle_req_set_properties(ctx, *it, msg);
                    break;
                case MessageType::REQ_SET_COLOR_VALUES:
                    result = handle_req_set_color_values(ctx, *it, msg);
                    break;
                case MessageType::REQ_SET_DATA_ORIGIN:
                    result = handle_req_set_data_origin(ctx, *it, msg);
                    break;
                case MessageType::REQ_APPLY_STYLE:
                    result = handle_req_apply_style(ctx, *it, msg);
                    break;
                case MessageType::REQ_ADD_ANNOTATION:
                    result = handle_req_add_annotation(ctx, *it, msg);
                    break;
                case MessageType::REQ_CLEAR_ANNOTATIONS:
                    result = handle_req_clear_annotations(ctx, *it, msg);
                    break;
                case MessageType::REQ_ADD_KNOB:
                    result = handle_req_add_knob(ctx, *it, msg);
                    break;
                case MessageType::REQ_DESTROY_FIGURE:
                    result = handle_req_destroy_figure(ctx, *it, msg);
                    break;
                case MessageType::REQ_LIST_FIGURES:
                    result = handle_req_list_figures(ctx, *it, msg);
                    break;
                case MessageType::REQ_RECONNECT:
                    result = handle_req_reconnect(ctx, *it, msg);
                    break;
                case MessageType::REQ_DISCONNECT:
                    result = handle_req_disconnect(ctx, *it, msg);
                    break;
                case MessageType::REQ_GET_SNAPSHOT:
                    result = handle_req_get_snapshot(ctx, *it, msg);
                    break;
                case MessageType::REQ_ANIM_START:
                    result = handle_req_anim_start(ctx, *it, msg);
                    break;
                case MessageType::REQ_ANIM_STOP:
                    result = handle_req_anim_stop(ctx, *it, msg);
                    break;
                case MessageType::REQ_EXPORT_FIGURE:
                    result = handle_req_export_figure(ctx, *it, msg);
                    break;

                // ─── Topics (pub/sub) ───────────────────────────────────────
                case MessageType::REQ_DECLARE_TOPIC:
                    result = handle_req_declare_topic(ctx, *it, msg);
                    break;
                case MessageType::REQ_PUBLISH_TOPIC_SAMPLES:
                    result = handle_req_publish_topic_samples(ctx, *it, msg);
                    break;
                case MessageType::REQ_SUBSCRIBE_TOPIC:
                    result = handle_req_subscribe_topic(ctx, *it, msg);
                    break;
                case MessageType::REQ_UNSUBSCRIBE_TOPIC:
                    result = handle_req_unsubscribe_topic(ctx, *it, msg);
                    break;
                case MessageType::REQ_LIST_TOPICS:
                    result = handle_req_list_topics(ctx, *it, msg);
                    break;

                default:
                    std::cerr << "[spectra-backend] Unknown message type 0x" << std::hex
                              << static_cast<uint16_t>(msg.header.type) << std::dec
                              << " from window=" << it->window_id << "\n";
                    break;
            }
            publish_scope.reset();

            // Handle iterator advancement based on handler result
            switch (result)
            {
                case HandleResult::EraseAndContinue:
                    if (it->conn)
                        it->conn->close();
                    release_client_slot(ctx, *it, "disconnected");
                    it = clients.erase(it);
                    break;
                case HandleResult::Shutdown:
                    g_running.store(false, std::memory_order_relaxed);
                    ++it;
                    break;
                case HandleResult::Continue:
                default:
                    ++it;
                    break;
            }
        }

        // --- Bridge samples queued since the last iteration ---
        {
            PublishScope bridge_samples(ctx, MessageType::REQ_PUBLISH_TOPIC_SAMPLES);
            drain_topic_ingest(ctx, ingest_queue);
        }
        // --- Client changes whose time to reach the windows came ---
        flush_due(ctx);

        // --- Heartbeat monitor: stale agents + process reaping ---
        heartbeat.tick(ctx);

        // --- Shutdown rule for auto-spawned daemons: exit when no window is
        // left and no Python client or publisher is connected, after at least
        // one of them was.  (A script that only saves files never opens a
        // window; a script may close its windows and go on.)  Manually started
        // daemons stay alive as brokers until signaled.
        if (idle_exit)
        {
            bool has_client = false;
            for (const auto& c : clients)
            {
                if (c.handshake_done
                    && (c.client_type == ClientType::PUBLISHER
                        || c.client_type == ClientType::PYTHON || c.client_type == ClientType::APP)
                    && c.conn && c.conn->is_open())
                {
                    has_client = true;
                    break;
                }
            }
            if (has_client || !graph.is_empty())
            {
                had_agents = true;
            }
            else if (had_agents)
            {
                std::cerr << "[spectra-backend] No windows or clients left, shutting down\n";
                g_running.store(false, std::memory_order_relaxed);
            }
        }
    }

    // The changes that still wait, for windows that stay open.
    flush_waiting(ctx);

    // Cleanup
    if (udp_bridge)
        udp_bridge->stop();

    for (auto& c : clients)
    {
        if (c.conn)
            c.conn->close();
    }
    server.close();

    std::cerr << "[spectra-backend] Daemon stopped\n";
    return 0;
#endif   // !_WIN32
}
