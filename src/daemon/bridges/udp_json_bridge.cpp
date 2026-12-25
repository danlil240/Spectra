#include "udp_json_bridge.hpp"

#include <charconv>
#include <cstring>
#include <vector>

#include "../../ipc/transport.hpp"
#include "spectra/logger.hpp"
#include "text_message.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <climits>
    #include <system_error>
    #include <winsock2.h>
    #include <ws2tcpip.h>
#else
    #include <arpa/inet.h>
    #include <cerrno>
    #include <fcntl.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
#endif

namespace spectra::daemon
{

namespace
{

// Largest UDP payload over IPv4.
constexpr size_t MAX_DATAGRAM = 65507;

// How often the bridge thread checks for stop().
constexpr int POLL_TIMEOUT_MS = 100;

uint64_t steady_now_ns()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

#ifdef _WIN32

std::string socket_error()
{
    return std::system_category().message(::WSAGetLastError());
}

int open_udp_socket()
{
    // Never WSACleanup(): see new_socket() in ipc/transport.cpp.
    static const bool started = []
    {
        WSADATA data;
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    const SOCKET s = started ? ::socket(AF_INET, SOCK_DGRAM, 0) : INVALID_SOCKET;
    if (s == INVALID_SOCKET || s > static_cast<SOCKET>(INT_MAX))   // a handle has 32 bits
        return -1;
    ::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    // Without it another program could take over the port.
    const BOOL exclusive = TRUE;
    ::setsockopt(s,
                 SOL_SOCKET,
                 SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&exclusive),
                 sizeof(exclusive));
    u_long non_blocking = 1;
    ::ioctlsocket(s, FIONBIO, &non_blocking);
    return static_cast<int>(s);
}

int receive(int fd, std::vector<char>& buf)
{
    return ::recv(static_cast<SOCKET>(fd), buf.data(), static_cast<int>(MAX_DATAGRAM), 0);
}

void close_socket(int fd)
{
    ::closesocket(static_cast<SOCKET>(fd));
}

#else

std::string socket_error()
{
    return std::strerror(errno);
}

int open_udp_socket()
{
    #ifdef SOCK_CLOEXEC
    return ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    #else
    // macOS / BSD: no SOCK_CLOEXEC flag on socket(); set FD_CLOEXEC afterwards.
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0)
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
    #endif
}

ssize_t receive(int fd, std::vector<char>& buf)
{
    return ::recv(fd, buf.data(), MAX_DATAGRAM, MSG_DONTWAIT);
}

void close_socket(int fd)
{
    ::close(fd);
}

#endif

// How often datagrams that cannot be read are reported.
constexpr std::chrono::seconds LOG_INTERVAL{10};

// The start of a datagram, safe to print.
std::string excerpt(std::string_view data)
{
    constexpr size_t LENGTH = 40;
    std::string      out(data.substr(0, LENGTH));
    for (char& c : out)
        if (c < 0x20 || c > 0x7e)
            c = '.';
    return data.size() > LENGTH ? out + "..." : out;
}

// Dotted-quad IPv4 literal ("127.0.0.1").
bool is_ipv4_literal(std::string_view s)
{
    int parts = 0;
    while (true)
    {
        unsigned    octet = 0;
        const char* end   = s.data() + s.size();
        auto        res   = std::from_chars(s.data(), end, octet);
        const auto  len   = static_cast<size_t>(res.ptr - s.data());
        if (res.ec != std::errc{} || len == 0 || len > 3 || octet > 255)
            return false;
        ++parts;
        s.remove_prefix(len);
        if (s.empty())
            return parts == 4;
        if (s.front() != '.' || parts == 4)
            return false;
        s.remove_prefix(1);
    }
}

}   // namespace

bool parse_udp_bridge_spec(std::string_view spec, UdpBridgeConfig& cfg, std::string* error)
{
    auto set_error = [error](const std::string& msg)
    {
        if (error)
            *error = msg;
        return false;
    };

    std::string_view host;
    std::string_view port_str = spec;
    if (auto colon = spec.rfind(':'); colon != std::string_view::npos)
    {
        host     = spec.substr(0, colon);
        port_str = spec.substr(colon + 1);
        if (host.empty())
            return set_error("empty host in UDP bridge spec '" + std::string(spec) + "'");
    }

    unsigned port = 0;
    auto     res  = std::from_chars(port_str.data(), port_str.data() + port_str.size(), port);
    if (port_str.empty() || res.ec != std::errc{} || res.ptr != port_str.data() + port_str.size()
        || port > 65535)
    {
        return set_error("invalid UDP port in '" + std::string(spec) + "'");
    }

    if (!host.empty())
    {
        if (host != "localhost" && !is_ipv4_literal(host))
            return set_error("UDP bridge host must be an IPv4 address: '" + std::string(host)
                             + "'");
        cfg.bind_address = std::string(host);
    }
    cfg.port = static_cast<uint16_t>(port);
    return true;
}

bool is_loopback_address(std::string_view address)
{
    return address == "localhost" || address.substr(0, 4) == "127.";
}

UdpJsonBridge::UdpJsonBridge(UdpBridgeConfig config) : config_(std::move(config)) {}

UdpJsonBridge::~UdpJsonBridge()
{
    stop();
}

std::string UdpJsonBridge::describe() const
{
    uint16_t port = bound_port_.load();
    return "udp://" + config_.bind_address + ":" + std::to_string(port ? port : config_.port)
           + " -> " + config_.prefix + "/*";
}

bool UdpJsonBridge::is_running() const
{
    return running_.load(std::memory_order_acquire);
}

TopicBridgeStats UdpJsonBridge::stats() const
{
    std::lock_guard<std::mutex> lk(stats_mutex_);
    return stats_;
}

std::string UdpJsonBridge::status() const
{
    const TopicBridgeStats s = stats();
    if (s.messages_received == 0)
        return "no datagrams yet";
    std::string text = std::to_string(s.messages_received)
                       + (s.messages_received == 1 ? " datagram" : " datagrams");
    if (s.parse_errors > 0)
        text += ", " + std::to_string(s.parse_errors) + " not readable";
    if (s.topic_limit)
        text += ", topic limit " + std::to_string(config_.max_topics) + " reached";
    return text;
}

bool UdpJsonBridge::start(TopicSink& sink, uint64_t owner_id, std::string* error)
{
    auto set_error = [error](const std::string& msg)
    {
        if (error)
            *error = msg;
        return false;
    };

    if (running_.load())
        return set_error("UDP bridge already running");

    in_addr           addr{};
    const std::string host =
        config_.bind_address == "localhost" ? "127.0.0.1" : config_.bind_address;
    if (::inet_pton(AF_INET, host.c_str(), &addr) != 1)
        return set_error("invalid UDP bind address '" + config_.bind_address + "'");

    const int fd = open_udp_socket();
    if (fd < 0)
        return set_error("socket(): " + socket_error());

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port   = htons(config_.port);
    sa.sin_addr   = addr;
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0)
    {
        std::string msg = "bind(" + config_.bind_address + ":" + std::to_string(config_.port)
                          + "): " + socket_error();
        close_socket(fd);
        return set_error(msg);
    }

    sockaddr_in bound{};
    socklen_t   len = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0)
        bound_port_.store(ntohs(bound.sin_port));
    else
        bound_port_.store(config_.port);

    if (!is_loopback_address(config_.bind_address))
    {
        SPECTRA_LOG_WARN("bridge",
                         "UDP bridge listening on {} — any host that can reach this port can "
                         "publish topics (no authentication)",
                         describe());
    }

    fd_         = fd;
    sink_       = &sink;
    owner_id_   = owner_id;
    start_time_ = std::chrono::steady_clock::now();
    topics_.clear();
    {
        std::lock_guard<std::mutex> lk(stats_mutex_);
        stats_ = {};
    }
    logged_errors_ = 0;
    logged_limit_  = false;
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this]() { run(); });
    return true;
}

void UdpJsonBridge::stop()
{
    running_.store(false, std::memory_order_release);
    if (thread_.joinable())
        thread_.join();
    if (fd_ >= 0)
    {
        close_socket(fd_);
        fd_ = -1;
    }
    sink_ = nullptr;
}

void UdpJsonBridge::run()
{
    std::vector<char> buf(MAX_DATAGRAM + 1);
    while (running_.load(std::memory_order_acquire))
    {
        ipc::PollSocket socket{.fd = fd_};
        if (ipc::poll_sockets({&socket, 1}, POLL_TIMEOUT_MS) <= 0 || !socket.readable)
            continue;   // timeout or a signal: re-check running_

        // Drain everything that is ready before polling again.
        while (true)
        {
            const auto n = receive(fd_, buf);
            if (n < 0)
                break;   // EAGAIN (drained) or a transient error
            handle_datagram(std::string_view(buf.data(), static_cast<size_t>(n)), steady_now_ns());
        }
    }
}

void UdpJsonBridge::handle_datagram(std::string_view data, uint64_t receive_ns)
{
    TopicSink* sink = sink_;
    if (!sink)
        return;

    std::vector<std::vector<FlatField>> messages;
    std::string                         error;
    const size_t                        errors = decode_text_datagram(data, messages, &error);

    const double receive_s = std::chrono::duration<double>(std::chrono::steady_clock::time_point(
                                                               std::chrono::nanoseconds(receive_ns))
                                                           - start_time_)
                                 .count();

    uint64_t parsed = 0, published = 0, dropped = 0;
    bool     limit = false;
    for (const auto& fields : messages)
    {
        TopicIngestBatch batch;
        batch.owner_id      = owner_id_;
        batch.receive_ns    = receive_ns;
        batch.ring_capacity = config_.ring_capacity;
        size_t skipped      = 0;
        fan_out_message(fields, config_.prefix, receive_s, batch.fields, &skipped);
        dropped += skipped;

        // Enforce the per-bridge topic cap on names never seen before.
        std::erase_if(batch.fields,
                      [&](const TopicFieldSample& s)
                      {
                          if (topics_.count(s.name) != 0)
                              return false;
                          if (topics_.size() >= config_.max_topics)
                          {
                              ++dropped;
                              limit = true;
                              return true;
                          }
                          topics_.insert(s.name);
                          return false;
                      });
        if (batch.fields.empty())
            continue;

        ++parsed;
        const size_t n = batch.fields.size();
        if (sink->push(std::move(batch)))
            published += n;
        else
            dropped += n;
    }

    std::unique_lock<std::mutex> lk(stats_mutex_);
    stats_.messages_received += 1;
    stats_.messages_parsed += parsed;
    stats_.parse_errors += errors;
    stats_.samples_published += published;
    stats_.samples_dropped += dropped;
    stats_.topics_seen = static_cast<uint32_t>(topics_.size());
    stats_.topic_limit = stats_.topic_limit || limit;
    if (errors > 0)
        stats_.last_error = error + ": '" + excerpt(data) + "'";
    const TopicBridgeStats now = stats_;
    lk.unlock();
    log_problems(now);
}

void UdpJsonBridge::log_problems(const TopicBridgeStats& now)
{
    if (now.topic_limit && !logged_limit_)
    {
        logged_limit_ = true;
        SPECTRA_LOG_WARN("bridge",
                         "UDP port {}: the limit of {} topics is reached, fields with new names "
                         "are ignored",
                         bound_port_.load(),
                         config_.max_topics);
    }
    if (now.parse_errors == logged_errors_)
        return;
    const auto time = std::chrono::steady_clock::now();
    if (logged_errors_ != 0 && time - logged_at_ < LOG_INTERVAL)
        return;
    SPECTRA_LOG_WARN(
        "bridge",
        "UDP port {}: {} not readable (last: {})",
        bound_port_.load(),
        now.parse_errors == 1 ? "1 message" : std::to_string(now.parse_errors) + " messages",
        now.last_error);
    logged_errors_ = now.parse_errors;
    logged_at_     = time;
}

}   // namespace spectra::daemon
