#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
// clang-format off
    #include <winsock2.h>   // before windows.h
    #include <ws2tcpip.h>
    #include <windows.h>
// clang-format on
#else
    #include <fcntl.h>
    #include <netdb.h>
    #include <netinet/in.h>
    #include <netinet/tcp.h>
    #include <poll.h>
    #include <sys/ioctl.h>
    #include <sys/select.h>
    #include <sys/socket.h>
    #include <termios.h>
    #include <unistd.h>
    #if defined(__APPLE__)
        #include <IOKit/serial/ioss.h>
    #endif
#endif

#include "mavlink_transport.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// Connection strings
// ---------------------------------------------------------------------------

namespace
{

bool all_digits(std::string_view s)
{
    return !s.empty()
           && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::optional<int> parse_int(std::string_view s, int lo, int hi)
{
    int        v   = 0;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), v);
    if (!all_digits(s) || res.ec != std::errc() || v < lo || v > hi)
        return std::nullopt;
    return v;
}

// "host:port", "[v6]:port"; for a listener also ":port" and "port", and port 0
// lets the system choose one.
bool parse_host_port(std::string_view text, bool listener, MavlinkEndpoint& ep)
{
    std::string_view host;
    std::string_view port = text;
    const size_t     sep  = text.rfind(':');
    if (sep != std::string_view::npos)
    {
        host = text.substr(0, sep);
        port = text.substr(sep + 1);
    }
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    else if (host.find(':') != std::string_view::npos)
        return false;   // an IPv6 address needs brackets
    if (host.empty() && !listener)
        return false;

    const auto p = parse_int(port, listener ? 0 : 1, 65535);
    if (!p)
        return false;
    ep.host = std::string(host);
    ep.port = static_cast<uint16_t>(*p);
    return true;
}

bool is_com_port(std::string_view s)
{
    return s.size() >= 4 && (s[0] == 'C' || s[0] == 'c') && (s[1] == 'O' || s[1] == 'o')
           && (s[2] == 'M' || s[2] == 'm') && s[3] >= '0' && s[3] <= '9';
}

// "device", "device:baud" or "device,baud".
bool parse_serial(std::string_view text, MavlinkEndpoint& ep)
{
    const size_t sep = text.find_last_of(":,");
    if (sep != std::string_view::npos)
    {
        const auto baud = parse_int(text.substr(sep + 1), 1, 20000000);
        if (!baud)
            return false;
        ep.baud = *baud;
        text    = text.substr(0, sep);
    }
    if (text.empty())
        return false;
    ep.type   = MavlinkLinkType::Serial;
    ep.device = std::string(text);
    return true;
}

}   // namespace

std::string MavlinkEndpoint::to_string() const
{
    const bool        v6        = host.find(':') != std::string::npos;
    const std::string host_port = (v6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
    switch (type)
    {
        case MavlinkLinkType::UdpListen:
            return "udp://" + host_port;
        case MavlinkLinkType::UdpConnect:
            return "udpout://" + host_port;
        case MavlinkLinkType::Tcp:
            return "tcp://" + host_port;
        case MavlinkLinkType::Serial:
            return "serial://" + device + ":" + std::to_string(baud);
    }
    return {};
}

std::optional<MavlinkEndpoint> parse_mavlink_endpoint(std::string_view text, std::string& error)
{
    constexpr std::string_view blanks = " \t\r\n";
    const size_t               first  = text.find_first_not_of(blanks);
    if (first == std::string_view::npos)
        text = {};
    else
        text = text.substr(first, text.find_last_not_of(blanks) - first + 1);

    const std::string shown(text);
    auto              check = [&](bool                   ok,
                     const MavlinkEndpoint& ep,
                     const char*            expected) -> std::optional<MavlinkEndpoint>
    {
        if (ok)
            return ep;
        error = "\"" + shown + "\" is not a connection: expected " + expected;
        return std::nullopt;
    };

    MavlinkEndpoint ep;
    if (all_digits(text))
        return check(parse_host_port(text, true, ep), ep, "a port from 1 to 65535");
    if ((!text.empty() && text.front() == '/') || is_com_port(text))
        return check(parse_serial(text, ep), ep, "DEVICE or DEVICE:BAUD");

    const size_t           colon  = text.find(':');
    const std::string_view scheme = text.substr(0, colon);
    std::string_view       rest;
    if (colon != std::string_view::npos)
        rest = text.substr(colon + 1);
    if (rest.starts_with("//"))
        rest.remove_prefix(2);

    if (scheme == "serial")
        return check(parse_serial(rest, ep), ep, "serial://DEVICE or serial://DEVICE:BAUD");

    if (!rest.empty() && rest.back() == '/')
        rest.remove_suffix(1);
    if (scheme == "udp" || scheme == "udpin")
    {
        const bool ok = parse_host_port(rest, true, ep);
        if (ep.host == "0.0.0.0")
            ep.host.clear();
        return check(ok, ep, "udp://:PORT");
    }
    if (scheme == "udpout")
    {
        ep.type = MavlinkLinkType::UdpConnect;
        return check(parse_host_port(rest, false, ep), ep, "udpout://HOST:PORT");
    }
    if (scheme == "tcp" || scheme == "tcpout")
    {
        ep.type = MavlinkLinkType::Tcp;
        return check(parse_host_port(rest, false, ep), ep, "tcp://HOST:PORT");
    }
    return check(false, ep, "udp://, udpout://, tcp:// or serial://");
}

// ---------------------------------------------------------------------------
// Sockets
// ---------------------------------------------------------------------------

namespace
{

std::string system_message(int code)
{
    return std::error_code(code, std::system_category()).message();
}

#if defined(_WIN32)

using socket_t               = SOCKET;
constexpr socket_t NO_SOCKET = INVALID_SOCKET;

int last_socket_error()
{
    return ::WSAGetLastError();
}
void close_socket(socket_t s)
{
    ::closesocket(s);
}
bool is_would_block(int e)
{
    return e == WSAEWOULDBLOCK || e == WSAEINTR;
}
bool is_connect_pending(int e)
{
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
// About one datagram, not about the socket: something sent earlier found nobody
// listening, or what arrived is too large to be MAVLink.
bool is_datagram_error(int e)
{
    return e == WSAECONNRESET || e == WSAECONNREFUSED || e == WSAENETRESET || e == WSAEHOSTUNREACH
           || e == WSAENETUNREACH || e == WSAEMSGSIZE;
}
bool set_non_blocking(socket_t s)
{
    u_long on = 1;
    return ::ioctlsocket(s, FIONBIO, &on) == 0;
}
constexpr int TIMED_OUT = WSAETIMEDOUT;
using io_size_t         = int;

struct SocketLibrary
{
    SocketLibrary()
    {
        WSADATA data;
        ok = ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~SocketLibrary()
    {
        if (ok)
            ::WSACleanup();
    }
    SocketLibrary(const SocketLibrary&)            = delete;
    SocketLibrary& operator=(const SocketLibrary&) = delete;

    bool ok{false};
};

#else

using socket_t               = int;
constexpr socket_t NO_SOCKET = -1;

int last_socket_error()
{
    return errno;
}
void close_socket(socket_t s)
{
    ::close(s);
}
bool is_would_block(int e)
{
    return e == EAGAIN || e == EWOULDBLOCK || e == EINTR;
}
bool is_connect_pending(int e)
{
    return e == EINPROGRESS || e == EINTR;
}
// About something sent earlier that found nobody listening, not the socket.
bool is_datagram_error(int e)
{
    return e == ECONNREFUSED || e == ECONNRESET || e == EHOSTUNREACH || e == ENETUNREACH;
}
bool set_non_blocking(socket_t s)
{
    const int flags = ::fcntl(s, F_GETFL, 0);
    return flags >= 0 && ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0
           && ::fcntl(s, F_SETFD, FD_CLOEXEC) == 0;
}
constexpr int TIMED_OUT = ETIMEDOUT;
using io_size_t         = size_t;

struct SocketLibrary
{
    SocketLibrary() {}
};

#endif

#if defined(MSG_NOSIGNAL)
constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
constexpr int SEND_FLAGS = 0;
#endif

// UDP receive buffer requested from the kernel: rides out bursts at high
// telemetry rates (the default can be a few KiB).
constexpr int RECEIVE_BUFFER_BYTES = 1 << 20;

// For options whose failure is harmless.
void set_int_option(socket_t s, int level, int name, int value)
{
    (void)::setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
}

// Waits until `s` is readable (or writable); false on timeout.
bool wait_socket(socket_t s, bool for_write, int timeout_ms)
{
#if defined(_WIN32)
    // select() rather than WSAPoll(), which does not report a refused connect on
    // older Windows 10.
    fd_set set;
    fd_set except;
    FD_ZERO(&set);
    FD_ZERO(&except);
    FD_SET(s, &set);
    FD_SET(s, &except);
    timeval tv{};
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    return ::select(0, for_write ? nullptr : &set, for_write ? &set : nullptr, &except, &tv) > 0;
#else
    pollfd pfd{};
    pfd.fd     = s;
    pfd.events = for_write ? POLLOUT : POLLIN;
    return ::poll(&pfd, 1, timeout_ms) > 0;
#endif
}

struct SocketAddress
{
    sockaddr_storage storage{};
    socklen_t        length{0};

    const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&storage); }
    int             family() const { return storage.ss_family; }
    bool            operator==(const SocketAddress& o) const
    {
        return length == o.length
               && std::memcmp(&storage, &o.storage, static_cast<size_t>(length)) == 0;
    }
};

std::vector<SocketAddress> lookup(const std::string& host, uint16_t port, int socktype, int flags)
{
    addrinfo hints{};
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = socktype;
    hints.ai_flags    = flags;

    std::vector<SocketAddress> result;
    addrinfo*                  list = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list) != 0)
        return result;
    for (const addrinfo* a = list; a; a = a->ai_next)
    {
        SocketAddress addr;
        if (static_cast<size_t>(a->ai_addrlen) > sizeof(addr.storage))
            continue;
        std::memcpy(&addr.storage, a->ai_addr, static_cast<size_t>(a->ai_addrlen));
        addr.length = static_cast<socklen_t>(a->ai_addrlen);
        result.push_back(addr);
    }
    ::freeaddrinfo(list);
    return result;
}

// A name lookup cannot be interrupted and may take many seconds, so it runs on a
// thread of its own, which is left behind when `stop` is set.
std::vector<SocketAddress> resolve(const std::string&       host,
                                   uint16_t                 port,
                                   int                      socktype,
                                   const std::atomic<bool>& stop)
{
    if (auto numeric = lookup(host, port, socktype, AI_NUMERICHOST); !numeric.empty())
        return numeric;

    struct Job
    {
        std::mutex                 mutex;
        std::condition_variable    cv;
        bool                       done{false};
        std::vector<SocketAddress> result;
    };
    auto job = std::make_shared<Job>();
    std::thread(
        [job, host, port, socktype]()
        {
            const SocketLibrary   library;
            auto                  found = lookup(host, port, socktype, 0);
            const std::lock_guard lock(job->mutex);
            job->result = std::move(found);
            job->done   = true;
            job->cv.notify_all();
        })
        .detach();

    std::unique_lock lock(job->mutex);
    while (!job->done && !stop.load(std::memory_order_relaxed))
        job->cv.wait_for(lock, std::chrono::milliseconds(20));
    if (!job->done)
        return {};
    return std::move(job->result);
}

// Base of the three socket links: owns the socket.
class SocketTransport : public MavlinkTransport
{
   public:
    ~SocketTransport() override { close_handle(); }

    void close() override { close_handle(); }

   protected:
    void close_handle()
    {
        if (socket_ != NO_SOCKET)
            close_socket(socket_);
        socket_ = NO_SOCKET;
    }

    bool create(int family, int type)
    {
        close_handle();
        socket_ = ::socket(family, type, 0);
        if (socket_ == NO_SOCKET)
            return false;
#if defined(SO_NOSIGPIPE)
        set_int_option(socket_, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
        return set_non_blocking(socket_);
    }

    // Reads what is there, waiting up to `timeout_ms` for something.  Returns the
    // byte count, or -1 with the socket error in `code` (0: nothing arrived).
    int receive(uint8_t* buf, size_t capacity, int timeout_ms, SocketAddress* from, int& code)
    {
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            sockaddr*  addr     = nullptr;
            socklen_t* addr_len = nullptr;
            if (from)
            {
                from->length = sizeof(from->storage);
                addr         = reinterpret_cast<sockaddr*>(&from->storage);
                addr_len     = &from->length;
            }
            const auto n = ::recvfrom(socket_,
                                      reinterpret_cast<char*>(buf),
                                      static_cast<io_size_t>(capacity),
                                      0,
                                      addr,
                                      addr_len);
            if (n >= 0)
                return static_cast<int>(n);
            code = last_socket_error();
            if (!is_would_block(code))
                return -1;
            code = 0;
            if (attempt == 0 && !wait_socket(socket_, false, timeout_ms))
                return -1;
        }
        return -1;
    }

    // read() of the two datagram links.
    int receive_datagram(uint8_t*       buf,
                         size_t         capacity,
                         int            timeout_ms,
                         SocketAddress* from,
                         std::string&   error)
    {
        int       code = 0;
        const int n    = receive(buf, capacity, timeout_ms, from, code);
        if (n >= 0)
            return n;
        if (code == 0 || is_datagram_error(code))
            return 0;
        error = "receive failed: " + system_message(code);
        return -1;
    }

    // `to`: nullptr for a connected socket.
    bool send(const uint8_t* data, size_t n, const SocketAddress* to)
    {
        if (socket_ == NO_SOCKET)
            return false;
        const char* bytes = reinterpret_cast<const char*>(data);
        const auto  size  = static_cast<io_size_t>(n);
        const auto  sent  = to ? ::sendto(socket_, bytes, size, SEND_FLAGS, to->get(), to->length)
                               : ::send(socket_, bytes, size, SEND_FLAGS);
        return sent >= 0 && static_cast<size_t>(sent) == n;
    }

    SocketLibrary library_;   // declared first: outlives the socket
    socket_t      socket_{NO_SOCKET};
};

// ── UDP, listening ─────────────────────────────────────────────────────────

class UdpListenTransport final : public SocketTransport
{
   public:
    explicit UdpListenTransport(MavlinkEndpoint ep) : ep_(std::move(ep)) {}

    bool open(const std::atomic<bool>& /*stop*/, std::string& error) override
    {
        std::string host = ep_.host;
        if (host.empty())
            host = "0.0.0.0";
        else if (host == "localhost")
            host = "127.0.0.1";
        const auto addr = lookup(host, ep_.port, SOCK_DGRAM, AI_NUMERICHOST | AI_PASSIVE);
        if (addr.empty())
        {
            error = host + " is not a local IP address (udpout:// sends to a host)";
            return false;
        }
        if (!create(addr[0].family(), SOCK_DGRAM))
        {
            error = "socket creation failed: " + system_message(last_socket_error());
            return false;
        }
        set_int_option(socket_, SOL_SOCKET, SO_RCVBUF, RECEIVE_BUFFER_BYTES);
        if (::bind(socket_, addr[0].get(), addr[0].length) != 0)
        {
            error = "bind failed on port " + std::to_string(ep_.port) + ": "
                    + system_message(last_socket_error());
            close_handle();
            return false;
        }
        peers_.clear();
        return true;
    }

    uint16_t local_port() const override
    {
        SocketAddress a;
        a.length = sizeof(a.storage);
        if (socket_ == NO_SOCKET
            || ::getsockname(socket_, reinterpret_cast<sockaddr*>(&a.storage), &a.length) != 0)
            return 0;
        // The port is at the same place in an IPv4 and an IPv6 address.
        return ntohs(reinterpret_cast<const sockaddr_in*>(&a.storage)->sin_port);
    }

    int read(uint8_t* buf, size_t capacity, int timeout_ms, std::string& error) override
    {
        return receive_datagram(buf, capacity, timeout_ms, &last_sender_, error);
    }

    void accept_sender() override
    {
        const auto now = std::chrono::steady_clock::now();
        const auto it  = std::find_if(peers_.begin(),
                                     peers_.end(),
                                     [&](const Peer& p) { return p.address == last_sender_; });
        if (it != peers_.end())
        {
            it->last_heard = now;
            return;
        }
        std::erase_if(peers_, [&](const Peer& p) { return now - p.last_heard > PEER_TIMEOUT; });
        if (peers_.size() < MAX_PEERS)
            peers_.push_back({last_sender_, now});
    }

    // To every vehicle heard from lately; the frame itself says who it is for.
    bool write(const uint8_t* data, size_t n) override
    {
        const auto now  = std::chrono::steady_clock::now();
        bool       sent = false;
        for (const Peer& p : peers_)
            if (now - p.last_heard <= PEER_TIMEOUT && send(data, n, &p.address))
                sent = true;
        return sent;
    }

    bool is_stream() const override { return false; }

   private:
    struct Peer
    {
        SocketAddress                         address;
        std::chrono::steady_clock::time_point last_heard;
    };
    static constexpr std::chrono::seconds PEER_TIMEOUT{60};
    static constexpr size_t               MAX_PEERS = 32;

    MavlinkEndpoint   ep_;
    SocketAddress     last_sender_;
    std::vector<Peer> peers_;
};

// ── UDP, connecting ────────────────────────────────────────────────────────

class UdpConnectTransport final : public SocketTransport
{
   public:
    explicit UdpConnectTransport(MavlinkEndpoint ep) : ep_(std::move(ep)) {}

    bool open(const std::atomic<bool>& stop, std::string& error) override
    {
        const auto addresses = resolve(ep_.host, ep_.port, SOCK_DGRAM, stop);
        if (addresses.empty())
        {
            error = "unknown host " + ep_.host;
            return false;
        }
        for (const SocketAddress& a : addresses)
        {
            // connect() only fixes the peer: datagrams of others are not read.
            if (create(a.family(), SOCK_DGRAM) && ::connect(socket_, a.get(), a.length) == 0)
            {
                set_int_option(socket_, SOL_SOCKET, SO_RCVBUF, RECEIVE_BUFFER_BYTES);
                return true;
            }
            error = "cannot reach " + ep_.host + ": " + system_message(last_socket_error());
            close_handle();
        }
        return false;
    }

    int read(uint8_t* buf, size_t capacity, int timeout_ms, std::string& error) override
    {
        return receive_datagram(buf, capacity, timeout_ms, nullptr, error);
    }

    bool write(const uint8_t* data, size_t n) override { return send(data, n, nullptr); }
    bool is_stream() const override { return false; }

   private:
    MavlinkEndpoint ep_;
};

// ── TCP client ─────────────────────────────────────────────────────────────

class TcpTransport final : public SocketTransport
{
   public:
    explicit TcpTransport(MavlinkEndpoint ep) : ep_(std::move(ep)) {}

    bool open(const std::atomic<bool>& stop, std::string& error) override
    {
        const auto addresses = resolve(ep_.host, ep_.port, SOCK_STREAM, stop);
        if (addresses.empty())
        {
            error = "unknown host " + ep_.host;
            return false;
        }
        for (const SocketAddress& a : addresses)
        {
            if (stop.load(std::memory_order_relaxed))
                return false;
            const int code =
                create(a.family(), SOCK_STREAM) ? connect_to(a, stop) : last_socket_error();
            if (code == 0)
            {
                set_int_option(socket_, IPPROTO_TCP, TCP_NODELAY, 1);
                set_int_option(socket_, SOL_SOCKET, SO_KEEPALIVE, 1);
                return true;
            }
            error = "cannot connect to " + ep_.host + ":" + std::to_string(ep_.port) + ": "
                    + system_message(code);
            close_handle();
        }
        return false;
    }

    int read(uint8_t* buf, size_t capacity, int timeout_ms, std::string& error) override
    {
        int       code = 0;
        const int n    = receive(buf, capacity, timeout_ms, nullptr, code);
        if (n > 0)
            return n;
        if (n < 0 && code == 0)
            return 0;
        error = n == 0 ? "connection closed by " + ep_.host
                       : "connection lost: " + system_message(code);
        return -1;
    }

    bool write(const uint8_t* data, size_t n) override { return send(data, n, nullptr); }
    bool is_stream() const override { return true; }

   private:
    static constexpr int CONNECT_TIMEOUT_MS = 5000;

    // 0 when connected, otherwise the socket error.
    int connect_to(const SocketAddress& a, const std::atomic<bool>& stop)
    {
        if (::connect(socket_, a.get(), a.length) == 0)
            return 0;
        const int code = last_socket_error();
        if (!is_connect_pending(code))
            return code;

        constexpr int step = 20;
        for (int waited = 0; waited < CONNECT_TIMEOUT_MS; waited += step)
        {
            if (stop.load(std::memory_order_relaxed))
                break;
            if (!wait_socket(socket_, true, step))
                continue;
            int       result = 0;
            socklen_t len    = sizeof(result);
            if (::getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&result), &len)
                != 0)
                return last_socket_error();
            return result;
        }
        return TIMED_OUT;
    }

    MavlinkEndpoint ep_;
};

// ---------------------------------------------------------------------------
// Serial port
// ---------------------------------------------------------------------------

#if defined(_WIN32)

class SerialTransport final : public MavlinkTransport
{
   public:
    explicit SerialTransport(MavlinkEndpoint ep) : ep_(std::move(ep)) {}
    ~SerialTransport() override { close_handle(); }

    bool open(const std::atomic<bool>& /*stop*/, std::string& error) override
    {
        close_handle();
        // The prefix is needed for COM10 and above and works for all.
        const std::string path = "\\\\.\\" + ep_.device;
        handle_                = ::CreateFileA(path.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                0,
                                nullptr,
                                OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            return fail("cannot open " + ep_.device, error);

        DCB dcb{};
        dcb.DCBlength = sizeof(dcb);
        if (!::GetCommState(handle_, &dcb))
            return fail(ep_.device + " is not a serial port", error);
        dcb.BaudRate        = static_cast<DWORD>(ep_.baud);
        dcb.ByteSize        = 8;
        dcb.Parity          = NOPARITY;
        dcb.StopBits        = ONESTOPBIT;
        dcb.fBinary         = TRUE;
        dcb.fParity         = FALSE;
        dcb.fOutxCtsFlow    = FALSE;
        dcb.fOutxDsrFlow    = FALSE;
        dcb.fDsrSensitivity = FALSE;
        dcb.fOutX           = FALSE;
        dcb.fInX            = FALSE;
        dcb.fErrorChar      = FALSE;
        dcb.fNull           = FALSE;
        dcb.fAbortOnError   = FALSE;
        dcb.fDtrControl     = DTR_CONTROL_ENABLE;
        dcb.fRtsControl     = RTS_CONTROL_ENABLE;
        if (!::SetCommState(handle_, &dcb))
            return fail("cannot set " + ep_.device + " to " + std::to_string(ep_.baud) + " baud",
                        error);
        ::SetupComm(handle_, 1 << 16, 1 << 12);
        ::PurgeComm(handle_, PURGE_RXCLEAR | PURGE_TXCLEAR);
        read_timeout_ms_ = -1;
        return true;
    }

    int read(uint8_t* buf, size_t capacity, int timeout_ms, std::string& error) override
    {
        if (timeout_ms != read_timeout_ms_)
        {
            // Return as soon as there is any data, at the latest after the
            // timeout; a write never waits longer than 50 ms.
            COMMTIMEOUTS t{};
            t.ReadIntervalTimeout         = MAXDWORD;
            t.ReadTotalTimeoutMultiplier  = MAXDWORD;
            t.ReadTotalTimeoutConstant    = static_cast<DWORD>(std::max(timeout_ms, 1));
            t.WriteTotalTimeoutMultiplier = 0;
            t.WriteTotalTimeoutConstant   = 50;
            ::SetCommTimeouts(handle_, &t);
            read_timeout_ms_ = timeout_ms;
        }
        DWORD n = 0;
        if (!::ReadFile(handle_, buf, static_cast<DWORD>(capacity), &n, nullptr))
        {
            error = ep_.device + " is gone: " + system_message(static_cast<int>(::GetLastError()));
            return -1;
        }
        return static_cast<int>(n);
    }

    bool write(const uint8_t* data, size_t n) override
    {
        DWORD written = 0;
        return handle_ != INVALID_HANDLE_VALUE
               && ::WriteFile(handle_, data, static_cast<DWORD>(n), &written, nullptr)
               && written == n;
    }

    void close() override { close_handle(); }
    bool is_stream() const override { return true; }

   private:
    void close_handle()
    {
        if (handle_ != INVALID_HANDLE_VALUE)
            ::CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }

    bool fail(const std::string& what, std::string& error)
    {
        error = what + ": " + system_message(static_cast<int>(::GetLastError()));
        close_handle();
        return false;
    }

    MavlinkEndpoint ep_;
    HANDLE          handle_{INVALID_HANDLE_VALUE};
    int             read_timeout_ms_{-1};
};

#else

// termios constant of a baud rate; nullopt when the platform has none.
std::optional<speed_t> termios_speed(int baud)
{
    struct Speed
    {
        int     baud;
        speed_t constant;
    };
    static constexpr Speed speeds[] = {
        {1200, B1200},
        {2400, B2400},
        {4800, B4800},
        {9600, B9600},
        {19200, B19200},
        {38400, B38400},
        {57600, B57600},
        {115200, B115200},
        {230400, B230400},
    #if defined(B460800)
        {460800, B460800},
    #endif
    #if defined(B500000)
        {500000, B500000},
    #endif
    #if defined(B921600)
        {921600, B921600},
    #endif
    #if defined(B1000000)
        {1000000, B1000000},
    #endif
    #if defined(B1500000)
        {1500000, B1500000},
    #endif
    #if defined(B2000000)
        {2000000, B2000000},
    #endif
    #if defined(B3000000)
        {3000000, B3000000},
    #endif
    };
    for (const Speed& s : speeds)
        if (s.baud == baud)
            return s.constant;
    return std::nullopt;
}

class SerialTransport final : public MavlinkTransport
{
   public:
    explicit SerialTransport(MavlinkEndpoint ep) : ep_(std::move(ep)) {}
    ~SerialTransport() override { close_handle(); }

    bool open(const std::atomic<bool>& /*stop*/, std::string& error) override
    {
        close_handle();
        // O_NONBLOCK also keeps open() from waiting for a carrier signal.
        fd_ = ::open(ep_.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0)
            return fail("cannot open " + ep_.device, error);

        termios tio{};
        if (::tcgetattr(fd_, &tio) != 0)
            return fail(ep_.device + " is not a serial port", error);
        ::cfmakeraw(&tio);
        tio.c_cflag |= CLOCAL | CREAD;
        tio.c_cflag &= ~static_cast<tcflag_t>(CSTOPB | HUPCL);
    #if defined(CRTSCTS)
        tio.c_cflag &= ~static_cast<tcflag_t>(CRTSCTS);
    #endif
        // With O_NONBLOCK: "nothing yet" is EAGAIN, so that 0 can only mean gone.
        tio.c_cc[VMIN]  = 1;
        tio.c_cc[VTIME] = 0;

        const std::string cannot_set =
            "cannot set " + ep_.device + " to " + std::to_string(ep_.baud) + " baud";
        const auto speed = termios_speed(ep_.baud);

    #if !defined(__APPLE__)
        if (!speed)
        {
            errno = EINVAL;
            return fail(cannot_set, error);
        }
    #endif
        const speed_t standard = speed.value_or(B9600);
        if (::cfsetispeed(&tio, standard) != 0 || ::cfsetospeed(&tio, standard) != 0
            || ::tcsetattr(fd_, TCSANOW, &tio) != 0)
            return fail(cannot_set, error);
    #if defined(__APPLE__)
        // Rates without a termios constant (above 230400) have their own call.
        speed_t any = static_cast<speed_t>(ep_.baud);
        if (!speed && ::ioctl(fd_, IOSSIOSPEED, &any) != 0)
            return fail(cannot_set, error);
    #endif
        ::tcflush(fd_, TCIOFLUSH);
        return true;
    }

    int read(uint8_t* buf, size_t capacity, int timeout_ms, std::string& error) override
    {
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            const ssize_t n = ::read(fd_, buf, capacity);
            if (n > 0)
                return static_cast<int>(n);
            if (n == 0 || !is_would_block(errno))
            {
                error = ep_.device + " is gone";
                if (n < 0)
                    error += ": " + system_message(errno);
                return -1;
            }
            if (attempt == 0 && !wait_readable(timeout_ms))
                return 0;
        }
        return 0;
    }

    bool write(const uint8_t* data, size_t n) override
    {
        return fd_ >= 0 && ::write(fd_, data, n) == static_cast<ssize_t>(n);
    }

    void close() override { close_handle(); }
    bool is_stream() const override { return true; }

   private:
    void close_handle()
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = -1;
    }

    // select(), because poll() does not support terminal devices on macOS.
    bool wait_readable(int timeout_ms) const
    {
        if (fd_ >= FD_SETSIZE)
            return wait_socket(fd_, false, timeout_ms);
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd_, &set);
        timeval tv{};
        tv.tv_sec  = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        return ::select(fd_ + 1, &set, nullptr, nullptr, &tv) > 0;
    }

    bool fail(const std::string& what, std::string& error)
    {
        error = what + ": " + system_message(errno);
        close_handle();
        return false;
    }

    MavlinkEndpoint ep_;
    int             fd_{-1};
};

#endif

}   // namespace

std::unique_ptr<MavlinkTransport> make_mavlink_transport(const MavlinkEndpoint& endpoint)
{
    switch (endpoint.type)
    {
        case MavlinkLinkType::UdpListen:
            return std::make_unique<UdpListenTransport>(endpoint);
        case MavlinkLinkType::UdpConnect:
            return std::make_unique<UdpConnectTransport>(endpoint);
        case MavlinkLinkType::Tcp:
            return std::make_unique<TcpTransport>(endpoint);
        case MavlinkLinkType::Serial:
            return std::make_unique<SerialTransport>(endpoint);
    }
    return nullptr;
}

}   // namespace spectra::adapters::px4
