#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#if __has_include(<spectra/version.hpp>)
    #include <spectra/version.hpp>
#endif

#include "../app/program_main.hpp"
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
    #include "../core/utf8_path.hpp"
    #include "../platform/win32_process.hpp"
#else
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

#ifdef _WIN32
// The spectra-window.exe next to this program.  No search along PATH: Windows
// would look in the current directory first.
std::string resolve_agent_path(const char* /*argv0*/)
{
    return spectra::path_to_utf8(spectra::platform::program_directory() / "spectra-window.exe");
}
#else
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

SPECTRA_PROGRAM_MAIN(int argc, char* argv[])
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
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
    // The terminal closed; nohup ignores it.
    if (std::signal(SIGHUP, signal_handler) == SIG_IGN)
        std::signal(SIGHUP, SIG_IGN);
#endif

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
    FigureStore    store;
    WindowFeed     feed(store);
    ProcessManager proc_mgr;
    proc_mgr.set_agent_path(agent_path);
    proc_mgr.set_socket_path(socket_path);

    std::vector<ClientSlot> clients;
    HeartbeatMonitor        heartbeat;
    TopicRegistry           topics;
    uint64_t                next_client_id = 1;

    SamplesChunkAssembler samples_chunks;
    PublishPacer          pacer;
    DaemonContext         ctx{graph,
                      store,
                      feed,
                      proc_mgr,
                      clients,
                      g_running,
                      topics,
                      idle_exit,
                      &samples_chunks,
                              {},
                      &pacer};
    ExportQueue           exports;
    ctx.exports = &exports;

    bool had_agents = false;

    // --- Topic bridges (UDP JSON/CSV) ---
    // Bridge threads only push into ingest_queue; this loop drains it, so the
    // figure store and client connections stay single-threaded.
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
    // It watches the listen fd + all client fds simultaneously so we never
    // block waiting for a new connection while existing clients have data.
    while (g_running.load(std::memory_order_relaxed))
    {
        // [0] = listen socket, [1..N] = client sockets
        std::vector<spectra::ipc::PollSocket> sockets;
        sockets.reserve(1 + clients.size());
        sockets.push_back({.fd = server.listen_fd()});
        for (auto& c : clients)
            sockets.push_back(
                {.fd = c.conn ? c.conn->fd() : -1, .want_write = waits_to_send(ctx, c)});

        // Wake immediately on socket activity; avoid spinning at 1,000 Hz when idle.
        // Wake in time for a client change that waits for the windows.
        int       poll_timeout_ms = udp_bridge ? 5 : 100;
        const int waiting_ms      = publish_timeout_ms(ctx);
        if (waiting_ms >= 0)
            poll_timeout_ms = std::min(poll_timeout_ms, waiting_ms);
        // The export thread does not wake the wait.
        if (exports.busy())
            poll_timeout_ms = std::min(poll_timeout_ms, 5);
        if (spectra::ipc::poll_sockets(sockets, poll_timeout_ms) < 0)
        {
            std::cerr << "[spectra-backend] poll() error\n";
            break;
        }

        // What waited for a socket with room (clients still match sockets here).
        for (size_t i = 0; i < clients.size(); ++i)
            if (sockets[1 + i].writable && clients[i].conn)
                clients[i].conn->flush();

        answer_exports(ctx);

        // Accept new connections
        if (sockets[0].readable)
        {
            auto new_conn = server.try_accept();
            if (new_conn)
            {
                std::cerr << "[spectra-backend] New connection (fd=" << new_conn->fd() << ")\n";
                ClientSlot slot;
                slot.conn = std::move(new_conn);
                slot.conn->set_buffered_send({});
                slot.client_id = next_client_id++;
                clients.push_back(std::move(slot));
            }
        }

        // Results keyed by fd. Erasing a slot below shifts every later client in
        // `clients`, so a positional lookup into sockets would test a client
        // against its neighbour's result and could block in recv(). Clients
        // accepted after the wait have no entry and are polled next time.
        std::unordered_set<int> readable_fds;
        for (size_t i = 1; i < sockets.size(); ++i)
        {
            if (sockets[i].readable)
                readable_fds.insert(sockets[i].fd);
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

            // Only recv() when data is ready for this client's fd
            if (!readable_fds.contains(it->conn->fd()))
            {
                ++it;
                continue;
            }

            auto msg_opt = it->conn->recv_arrived();
            if (!msg_opt && it->conn->is_open())
            {
                ++it;   // the rest of its message is still to come
                continue;
            }
            if (!msg_opt)
            {
                // Connection closed or error
                if (it->is_source_client)
                {
                    if (idle_exit && !others_use_backend(ctx, *it))
                    {
                        std::cerr << "[spectra-backend] Source app disconnected — shutting down\n";
                        proc_mgr.terminate_all();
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

            // A client's change may reach the windows later.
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
                case MessageType::REQ_APPLY_OPS:
                    result = handle_req_apply_ops(ctx, *it, msg);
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
                    if (const auto handled = handle_client_request(ctx, *it, msg))
                    {
                        result = *handled;
                        break;
                    }
                    std::cerr << "[spectra-backend] Unknown message type 0x" << std::hex
                              << static_cast<uint16_t>(msg.header.type) << std::dec
                              << " from window=" << it->window_id << "\n";
                    refuse_unknown_request(*it->conn, graph.session_id(), msg);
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
        end_apps_without_windows(ctx);
        drop_ended_figures(ctx);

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

    // The changes that still wait, for windows that stay open; one that does
    // not read them soon is left.
    flush_waiting(ctx);
    const auto drain_until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < drain_until)
    {
        std::vector<spectra::ipc::PollSocket> unsent;
        for (auto& c : clients)
            if (c.conn && c.conn->is_open() && c.conn->flush() && c.conn->unsent() > 0)
                unsent.push_back({.fd = c.conn->fd(), .want_write = true});
        if (unsent.empty() || spectra::ipc::poll_sockets(unsent, 100) < 0)
            break;
        // A client that still sends wakes poll_sockets() at once.
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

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
}
