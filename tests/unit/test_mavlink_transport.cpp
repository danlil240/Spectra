// Connection strings and live links: UDP, TCP and serial over loopback, and what
// the bridge sends on them.

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
// clang-format off
    #include <winsock2.h>
    #include <ws2tcpip.h>
// clang-format on
#else
    #include <arpa/inet.h>
    #include <fcntl.h>
    #include <netinet/in.h>
    #include <poll.h>
    #include <stdlib.h>
    #include <sys/socket.h>
    #include <unistd.h>
#endif

#include <gtest/gtest.h>

#include "adapters/px4/mavlink/mavlink_codec.hpp"
#include "adapters/px4/mavlink/mavlink_transport.hpp"
#include "mavlink_vectors.hpp"
#include "adapters/px4/mavlink/px4_bridge.hpp"

#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace spectra::adapters::px4;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace
{

#if defined(_WIN32)
using socket_t               = SOCKET;
constexpr socket_t NO_SOCKET = INVALID_SOCKET;

void close_socket(socket_t s)
{
    ::closesocket(s);
}

struct SocketLibrary
{
    SocketLibrary()
    {
        WSADATA data;
        ::WSAStartup(MAKEWORD(2, 2), &data);
    }
};
const SocketLibrary g_socket_library;
#else
using socket_t               = int;
constexpr socket_t NO_SOCKET = -1;

void close_socket(socket_t s)
{
    ::close(s);
}
#endif

sockaddr_in loopback(uint16_t port)
{
    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port        = htons(port);
    return a;
}

struct Accepted
{
    socket_t socket{NO_SOCKET};
};

// The vehicle's end of a link.
class TestSocket
{
   public:
    // Bound to a free loopback port.
    explicit TestSocket(int type) : s_(::socket(AF_INET, type, 0))
    {
        const sockaddr_in a = loopback(0);
        ok_ = s_ != NO_SOCKET && ::bind(s_, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
    }
    explicit TestSocket(Accepted a) : s_(a.socket), ok_(a.socket != NO_SOCKET) {}
    ~TestSocket()
    {
        if (s_ != NO_SOCKET)
            close_socket(s_);
    }
    TestSocket(const TestSocket&)            = delete;
    TestSocket& operator=(const TestSocket&) = delete;

    bool ok() const { return ok_; }

    uint16_t port() const
    {
        sockaddr_in a{};
        socklen_t   len = sizeof(a);
        ::getsockname(s_, reinterpret_cast<sockaddr*>(&a), &len);
        return ntohs(a.sin_port);
    }

    bool listen() { return ::listen(s_, 4) == 0; }

    // Not ok() when nobody connects in time.
    Accepted accept(std::chrono::milliseconds timeout = 5000ms)
    {
        return {readable(timeout) ? ::accept(s_, nullptr, nullptr) : NO_SOCKET};
    }

    void send_to(uint16_t port, const std::vector<uint8_t>& d)
    {
        const sockaddr_in a = loopback(port);
        EXPECT_GT(::sendto(s_,
                           reinterpret_cast<const char*>(d.data()),
                           static_cast<int>(d.size()),
                           0,
                           reinterpret_cast<const sockaddr*>(&a),
                           sizeof(a)),
                  0);
    }
    void send(const uint8_t* d, size_t n)
    {
        EXPECT_GT(::send(s_, reinterpret_cast<const char*>(d), static_cast<int>(n), 0), 0);
    }
    void send(const std::vector<uint8_t>& d) { send(d.data(), d.size()); }

    // Empty when nothing comes in time.  `from`: the sender's port.
    std::vector<uint8_t> receive(std::chrono::milliseconds timeout, uint16_t* from = nullptr)
    {
        if (!readable(timeout))
            return {};
        std::vector<uint8_t> buf(2048);
        sockaddr_in          a{};
        socklen_t            len = sizeof(a);
        const auto           n   = ::recvfrom(s_,
                                  reinterpret_cast<char*>(buf.data()),
                                  static_cast<int>(buf.size()),
                                  0,
                                  reinterpret_cast<sockaddr*>(&a),
                                  &len);
        buf.resize(n > 0 ? static_cast<size_t>(n) : 0);
        if (from)
            *from = ntohs(a.sin_port);
        return buf;
    }

   private:
    bool readable(std::chrono::milliseconds timeout)
    {
#if defined(_WIN32)
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s_, &set);
        timeval tv{};
        tv.tv_sec  = static_cast<long>(timeout.count() / 1000);
        tv.tv_usec = static_cast<long>(timeout.count() % 1000) * 1000;
        return ::select(0, &set, nullptr, nullptr, &tv) > 0;
#else
        pollfd p{s_, POLLIN, 0};
        return ::poll(&p, 1, static_cast<int>(timeout.count())) > 0;
#endif
    }

    socket_t s_{NO_SOCKET};
    bool     ok_{false};
};

bool eventually(const std::function<bool()>& cond, std::chrono::milliseconds timeout = 5000ms)
{
    const auto end = Clock::now() + timeout;
    while (!cond())
    {
        if (Clock::now() > end)
            return false;
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

const std::vector<uint8_t>& vector_frame(const std::string& label)
{
    for (const auto& v : spectra::test::mavlink_vectors())
        if (v.label == label)
            return v.frame;
    throw std::runtime_error("no vector " + label);
}

// ATTITUDE of vehicle 1 and of vehicle 2.
const std::vector<uint8_t>& attitude_1()
{
    return vector_frame("ATTITUDE, MAVLink 1");
}
const std::vector<uint8_t>& attitude_2()
{
    return vector_frame("ATTITUDE, MAVLink 2, cut zeros");
}

MavlinkEndpoint parse(const std::string& text)
{
    std::string error;
    const auto  ep = parse_mavlink_endpoint(text, error);
    EXPECT_TRUE(ep.has_value()) << text << ": " << error;
    return ep.value_or(MavlinkEndpoint{});
}

// Messages that arrive at `s` within `time`.
std::vector<TelemetryMessage> collect(TestSocket& s, std::chrono::milliseconds time)
{
    std::vector<TelemetryMessage> result;
    const auto                    end = Clock::now() + time;
    while (Clock::now() < end)
    {
        const auto d = s.receive(20ms);
        for (size_t at = 0; at < d.size();)
        {
            TelemetryMessage m;
            const size_t     n = decode_mavlink_frame(d.data() + at, d.size() - at, m);
            if (n == 0)
            {
                ADD_FAILURE() << "bytes that are no MAVLink frame";
                break;
            }
            result.push_back(std::move(m));
            at += n;
        }
    }
    return result;
}

}   // namespace

// ---------------------------------------------------------------------------
// Connection strings
// ---------------------------------------------------------------------------

TEST(MavlinkEndpointText, Forms)
{
    struct Case
    {
        const char* text;
        const char* canonical;
    };
    const Case cases[] = {
        {"14540", "udp://:14540"},
        {" udp://:14550 ", "udp://:14550"},
        {"udpin:0.0.0.0:14550", "udp://:14550"},
        {"udpin://192.168.1.5:14540", "udp://192.168.1.5:14540"},
        {"udp://14540", "udp://:14540"},
        {"udpout:192.168.1.10:14550", "udpout://192.168.1.10:14550"},
        {"udpout://drone.local:14550/", "udpout://drone.local:14550"},
        {"tcp:127.0.0.1:5760", "tcp://127.0.0.1:5760"},
        {"tcp://[::1]:5760", "tcp://[::1]:5760"},
        {"serial:///dev/ttyACM0:115200", "serial:///dev/ttyACM0:115200"},
        {"serial:/dev/ttyUSB0", "serial:///dev/ttyUSB0:57600"},
        {"/dev/ttyACM0", "serial:///dev/ttyACM0:57600"},
        {"/dev/ttyACM0,921600", "serial:///dev/ttyACM0:921600"},
        {"COM3", "serial://COM3:57600"},
        {"com12:115200", "serial://com12:115200"},
        {"serial://COM3:57600", "serial://COM3:57600"},
    };
    for (const Case& c : cases)
    {
        const MavlinkEndpoint ep = parse(c.text);
        EXPECT_EQ(ep.to_string(), c.canonical) << c.text;
        EXPECT_EQ(parse(ep.to_string()), ep) << c.text;
    }
    EXPECT_EQ(parse("tcp://[::1]:5760").host, "::1");
    EXPECT_EQ(parse("/dev/ttyACM0,921600").baud, 921600);
}

TEST(MavlinkEndpointText, ErrorsNameTheText)
{
    for (const std::string text : {"",
                                   "udp://",
                                   "udp://:70000",
                                   "udp://:abc",
                                   "70000",
                                   "tcp://:5760",
                                   "tcp://host",
                                   "tcp://host:0",
                                   "tcp://::1:5760",
                                   "udpout://:14550",
                                   "serial://",
                                   "/dev/ttyS0:x",
                                   "/dev/ttyS0:-5",
                                   "http://host:80",
                                   "host:14550"})
    {
        std::string error;
        EXPECT_FALSE(parse_mavlink_endpoint(text, error).has_value()) << text;
        EXPECT_NE(error.find("\"" + text + "\""), std::string::npos) << error;
    }
}

// ---------------------------------------------------------------------------
// UDP
// ---------------------------------------------------------------------------

TEST(MavlinkLink, UdpListenReceivesAndAnswersTheSender)
{
    Px4Bridge bridge;
    bridge.set_send_heartbeat(true);
    ASSERT_TRUE(bridge.init(parse("udp://127.0.0.1:0")));
    ASSERT_TRUE(bridge.start()) << bridge.last_error();
    ASSERT_NE(bridge.local_port(), 0);

    TestSocket vehicle(SOCK_DGRAM);
    TestSocket stranger(SOCK_DGRAM);
    ASSERT_TRUE(vehicle.ok() && stranger.ok());

    // Somebody who does not speak MAVLink gets no answer.
    stranger.send_to(bridge.local_port(), {'h', 'e', 'l', 'l', 'o'});
    vehicle.send_to(bridge.local_port(), attitude_1());
    ASSERT_TRUE(eventually([&] { return bridge.is_receiving(); }));
    EXPECT_EQ(bridge.channel_names(), std::vector<std::string>{"ATTITUDE"});

    const auto beat = vehicle.receive(3000ms);
    ASSERT_FALSE(beat.empty());
    TelemetryMessage m;
    ASSERT_GT(decode_mavlink_frame(beat.data(), beat.size(), m), 0u);
    EXPECT_EQ(m.name, "HEARTBEAT");
    EXPECT_EQ(m.sysid, SPECTRA_MAV_SYSID);
    EXPECT_TRUE(stranger.receive(50ms).empty());

    bridge.shutdown();
    EXPECT_EQ(bridge.state(), BridgeState::Stopped);
}

TEST(MavlinkLink, UdpPortInUseIsReportedAtOnce)
{
    TestSocket other(SOCK_DGRAM);
    ASSERT_TRUE(other.ok());
    Px4Bridge bridge;
    ASSERT_TRUE(bridge.init(parse("udp://127.0.0.1:" + std::to_string(other.port()))));
    EXPECT_FALSE(bridge.start());
    EXPECT_FALSE(bridge.is_active());
    EXPECT_NE(bridge.last_error().find("bind failed"), std::string::npos) << bridge.last_error();
}

TEST(MavlinkLink, UdpConnectSpeaksFirst)
{
    TestSocket vehicle(SOCK_DGRAM);
    ASSERT_TRUE(vehicle.ok());
    Px4Bridge bridge;
    bridge.set_send_heartbeat(true);
    ASSERT_TRUE(bridge.init(parse("udpout://127.0.0.1:" + std::to_string(vehicle.port()))));
    ASSERT_TRUE(bridge.start());

    uint16_t   from = 0;
    const auto beat = vehicle.receive(3000ms, &from);
    ASSERT_FALSE(beat.empty());
    vehicle.send_to(from, attitude_1());
    EXPECT_TRUE(eventually([&] { return bridge.is_receiving(); }));
}

// ---------------------------------------------------------------------------
// TCP
// ---------------------------------------------------------------------------

TEST(MavlinkLink, TcpSplitFramesAndReconnect)
{
    TestSocket server(SOCK_STREAM);
    ASSERT_TRUE(server.ok() && server.listen());

    Px4Bridge bridge;
    ASSERT_TRUE(bridge.init(parse("tcp://127.0.0.1:" + std::to_string(server.port()))));
    ASSERT_TRUE(bridge.start());
    {
        TestSocket conn(server.accept());
        ASSERT_TRUE(conn.ok());
        // A frame in two pieces, with noise in front and the next one behind.
        std::vector<uint8_t> bytes = {0x00, 0x11, 0x42};
        bytes.insert(bytes.end(), attitude_1().begin(), attitude_1().end());
        bytes.insert(bytes.end(), attitude_2().begin(), attitude_2().end());
        // The bridge gives up half a frame after 0.2 s, and a busy machine can stall
        // for longer than that between the pieces: then they are sent again.
        bool both = false;
        for (int attempt = 0; attempt < 5 && !both; ++attempt)
        {
            const auto before = bridge.total_messages();
            conn.send(bytes.data(), 20);
            std::this_thread::sleep_for(50ms);
            conn.send(bytes.data() + 20, bytes.size() - 20);
            both = eventually([&] { return bridge.total_messages() == before + 2; }, 1000ms);
        }
        ASSERT_TRUE(both) << bridge.total_messages();
    }

    // The server dropped the connection: the bridge comes back by itself.
    TestSocket again(server.accept());
    ASSERT_TRUE(again.ok());
    const auto before = bridge.total_messages();
    again.send(attitude_1());
    EXPECT_TRUE(
        eventually([&] { return bridge.total_messages() == before + 1 && bridge.is_receiving(); }));
    EXPECT_TRUE(bridge.last_error().empty()) << bridge.last_error();
}

// Noise that looks like the start of a long frame holds nothing up for good.
TEST(MavlinkLink, StreamRecoversFromAFalseStart)
{
    TestSocket server(SOCK_STREAM);
    ASSERT_TRUE(server.ok() && server.listen());
    Px4Bridge bridge;
    ASSERT_TRUE(bridge.init(parse("tcp://127.0.0.1:" + std::to_string(server.port()))));
    ASSERT_TRUE(bridge.start());
    TestSocket conn(server.accept());
    ASSERT_TRUE(conn.ok());

    std::vector<uint8_t> bytes = {0xFD, 0xFF, 0x00};
    bytes.insert(bytes.end(), attitude_1().begin(), attitude_1().end());
    conn.send(bytes);
    EXPECT_TRUE(eventually([&] { return bridge.total_messages() == 1; }));
}

TEST(MavlinkLink, TcpKeepsTryingAndStopsFast)
{
    uint16_t port = 0;
    {
        TestSocket unused(SOCK_STREAM);
        port = unused.port();
    }
    Px4Bridge bridge;
    ASSERT_TRUE(bridge.init(parse("tcp://127.0.0.1:" + std::to_string(port))));
    const auto t0 = Clock::now();
    ASSERT_TRUE(bridge.start());
    EXPECT_LT(Clock::now() - t0, 500ms);   // start() does not wait for the connection
    ASSERT_TRUE(eventually([&] { return !bridge.last_error().empty(); }, 10000ms));
    EXPECT_EQ(bridge.state(), BridgeState::Connecting);
    EXPECT_FALSE(bridge.is_connected());

    const auto t1 = Clock::now();
    bridge.shutdown();
    EXPECT_LT(Clock::now() - t1, 500ms);

    // Shutting down while a connection attempt is under way: nothing answers at
    // this address (reserved for documentation).
    ASSERT_TRUE(bridge.init(parse("tcp://192.0.2.1:5760")));
    ASSERT_TRUE(bridge.start());
    std::this_thread::sleep_for(50ms);
    const auto t2 = Clock::now();
    bridge.shutdown();
    EXPECT_LT(Clock::now() - t2, 500ms);
}

// ---------------------------------------------------------------------------
// Serial, through a pseudo terminal
// ---------------------------------------------------------------------------

#if !defined(_WIN32)

TEST(MavlinkLink, SerialBothWays)
{
    const int master = ::posix_openpt(O_RDWR | O_NOCTTY);
    ASSERT_GE(master, 0);
    ASSERT_EQ(::grantpt(master), 0);
    ASSERT_EQ(::unlockpt(master), 0);
    const std::string device = ::ptsname(master);

    Px4Bridge bridge;
    bridge.set_send_heartbeat(true);
    ASSERT_TRUE(bridge.init(parse("serial://" + device + ":115200")));
    ASSERT_TRUE(bridge.start());
    ASSERT_TRUE(eventually([&] { return bridge.state() == BridgeState::Listening; }))
        << bridge.last_error();

    // Bytes that a terminal treats specially go through unchanged.
    size_t frames = 0;
    for (const auto& v : spectra::test::mavlink_vectors())
    {
        ASSERT_EQ(::write(master, v.frame.data(), v.frame.size()),
                  static_cast<ssize_t>(v.frame.size()));
        ++frames;
    }
    EXPECT_TRUE(eventually([&] { return bridge.total_messages() == frames; }))
        << bridge.total_messages() << " of " << frames;
    EXPECT_EQ(bridge.crc_failures(), 0u);

    uint8_t buf[64];
    pollfd  p{master, POLLIN, 0};
    ASSERT_GT(::poll(&p, 1, 3000), 0);
    const ssize_t    n = ::read(master, buf, sizeof(buf));
    TelemetryMessage m;
    ASSERT_GT(n, 0);
    ASSERT_GT(decode_mavlink_frame(buf, static_cast<size_t>(n), m), 0u);
    EXPECT_EQ(m.name, "HEARTBEAT");

    // The cable is pulled.
    ::close(master);
    EXPECT_TRUE(eventually([&] { return bridge.state() == BridgeState::Connecting; }));
    EXPECT_TRUE(eventually([&] { return !bridge.last_error().empty(); }));
    const auto t = Clock::now();
    bridge.shutdown();
    EXPECT_LT(Clock::now() - t, 500ms);
}

TEST(MavlinkLink, SerialOpenErrors)
{
    Px4Bridge bridge;
    ASSERT_TRUE(bridge.init(parse("serial:///dev/no-such-port")));
    ASSERT_TRUE(bridge.start());
    EXPECT_TRUE(eventually(
        [&] { return bridge.last_error().find("/dev/no-such-port") != std::string::npos; }));
    bridge.shutdown();

    ASSERT_TRUE(bridge.init(parse("serial:///dev/null")));
    ASSERT_TRUE(bridge.start());
    EXPECT_TRUE(eventually(
        [&] { return bridge.last_error().find("not a serial port") != std::string::npos; }));
}

#endif

// ---------------------------------------------------------------------------
// What is sent
// ---------------------------------------------------------------------------

TEST(MavlinkSending, HeartbeatOncePerSecondAndNothingElse)
{
    TestSocket vehicle(SOCK_DGRAM);
    Px4Bridge  bridge;
    bridge.set_send_heartbeat(true);
    ASSERT_TRUE(bridge.init(parse("udpout://127.0.0.1:" + std::to_string(vehicle.port()))));
    ASSERT_TRUE(bridge.start());

    const auto sent = collect(vehicle, 2500ms);
    EXPECT_GE(sent.size(), 2u);
    EXPECT_LE(sent.size(), 3u);
    for (const auto& m : sent)
        EXPECT_EQ(m.name, "HEARTBEAT");
}

TEST(MavlinkSending, NothingByDefault)
{
    TestSocket vehicle(SOCK_DGRAM);
    Px4Bridge  bridge;
    bridge.set_rate_requests_allowed(false);
    ASSERT_TRUE(bridge.init(parse("udp://127.0.0.1:0")));
    ASSERT_TRUE(bridge.start());
    vehicle.send_to(bridge.local_port(), attitude_1());
    ASSERT_TRUE(eventually([&] { return bridge.is_receiving(); }));

    EXPECT_FALSE(bridge.request_message_rate(1, 1, 30, 50.0));
    EXPECT_TRUE(collect(vehicle, 1300ms).empty());
    EXPECT_EQ(bridge.frames_sent(), 0u);
}

TEST(MavlinkSending, RateRequestAndAnswer)
{
    using State = RateRequest::State;
    TestSocket vehicle(SOCK_DGRAM);
    Px4Bridge  bridge;
    const auto request_is = [&](State s)
    { return eventually([&] { return bridge.last_rate_request().state == s; }); };

    ASSERT_TRUE(bridge.init(parse("udp://127.0.0.1:0")));
    EXPECT_FALSE(bridge.request_message_rate(1, 1, 30, 50.0));   // not connected
    ASSERT_TRUE(bridge.start());
    vehicle.send_to(bridge.local_port(), attitude_1());
    ASSERT_TRUE(eventually([&] { return bridge.is_receiving(); }));

    EXPECT_FALSE(bridge.request_message_rate(1, 1, 199999, 50.0));   // no such message
    ASSERT_TRUE(bridge.request_message_rate(1, 1, 30, 50.0));
    EXPECT_EQ(vehicle.receive(3000ms), encode_set_message_interval(0, 1, 1, 30, 20000));
    ASSERT_TRUE(request_is(State::Sent));

    // COMMAND_ACK for SET_MESSAGE_INTERVAL, accepted (packed by pymavlink).
    vehicle.send_to(bridge.local_port(),
                    {0xFD, 0x0A, 0x00, 0x00, 0x01, 0x01, 0x01, 0x4D, 0x00, 0x00, 0xFF,
                     0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0xBE, 0x7A, 0x2A});
    EXPECT_TRUE(request_is(State::Accepted));

    // "Default rate" and "off", the latter refused.
    ASSERT_TRUE(bridge.request_message_rate(1, 1, 30, 0.0));
    EXPECT_EQ(vehicle.receive(3000ms), encode_set_message_interval(1, 1, 1, 30, 0));
    ASSERT_TRUE(bridge.request_message_rate(1, 1, 30, -1.0));
    EXPECT_EQ(vehicle.receive(3000ms), encode_set_message_interval(2, 1, 1, 30, -1));
    ASSERT_TRUE(request_is(State::Sent));
    vehicle.send_to(bridge.local_port(),
                    {0xFD, 0x0A, 0x00, 0x00, 0x01, 0x01, 0x01, 0x4D, 0x00, 0x00, 0xFF,
                     0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0xBE, 0x80, 0xB1});
    EXPECT_TRUE(request_is(State::Rejected));
    EXPECT_EQ(bridge.last_rate_request().result, 2);

    // Three requests were all that went out.
    EXPECT_TRUE(collect(vehicle, 100ms).empty());
    EXPECT_EQ(bridge.frames_sent(), 3u);
}
