#pragma once

// Byte links a MAVLink stream can arrive on: UDP (listening or connecting), TCP
// client, and serial port.  Each is chosen by one connection string.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace spectra::px4
{

enum class MavlinkLinkType
{
    UdpListen,    // wait for datagrams on a local port
    UdpConnect,   // send to (and hear from) one remote address
    Tcp,          // TCP client
    Serial,
};

struct MavlinkEndpoint
{
    MavlinkLinkType type{MavlinkLinkType::UdpListen};
    std::string     host;   // UdpListen: local address to bind, empty for all
    uint16_t        port{14540};
    std::string     device;   // Serial: "/dev/ttyACM0", "COM3"
    int             baud{57600};

    // Canonical connection string, e.g. "udp://:14540"; parses back to the same.
    std::string to_string() const;

    bool operator==(const MavlinkEndpoint&) const = default;
};

// Connection strings:
//
//   udp://:14540                    listen on a port (also udpin://, or just
//   udp://192.168.1.5:14540         "14540"); with an address: only on that one
//   udpout://192.168.1.10:14550     send to a remote address
//   tcp://127.0.0.1:5760            TCP client
//   serial:///dev/ttyACM0:115200    serial port, 57600 baud when not given; also
//   serial://COM3:57600             "/dev/ttyACM0", "/dev/ttyACM0,115200", "COM3"
//
// The "//" is optional ("udpin:0.0.0.0:14550", as in pymavlink).  IPv6
// addresses go in brackets.  nullopt with `error` set when the text is wrong.
std::optional<MavlinkEndpoint> parse_mavlink_endpoint(std::string_view text, std::string& error);

// One link.  Every call comes from the bridge's worker thread, except that a UDP
// listener is opened by the caller of Px4Bridge::start(); no read or write
// blocks for longer than its timeout.
class MavlinkTransport
{
   public:
    virtual ~MavlinkTransport() = default;

    // Opens the link.  Waiting (name lookup, TCP connect) ends early when `stop`
    // becomes true.  False with `error` set on failure; can be called again.
    virtual bool open(const std::atomic<bool>& stop, std::string& error) = 0;

    // Waits up to `timeout_ms` for data.  Returns the number of bytes read, 0 when
    // nothing arrived, or -1 with `error` set when the link is gone (close() and
    // open() it again).  A UDP link returns one datagram per call.
    virtual int read(uint8_t* buf, size_t capacity, int timeout_ms, std::string& error) = 0;

    // Sends `n` bytes without waiting; false when they were not sent.
    virtual bool write(const uint8_t* data, size_t n) = 0;

    virtual void close() = 0;

    // Port a UDP listener is bound to (of interest after asking for port 0).
    virtual uint16_t local_port() const { return 0; }

    // True for a byte stream (a frame can be split over several reads), false
    // when each read is one datagram of whole frames.
    virtual bool is_stream() const = 0;

    // The data last read held MAVLink frames: its sender is one to write to.
    // Only a UDP listener needs it, so that it never answers strangers.
    virtual void accept_sender() {}
};

std::unique_ptr<MavlinkTransport> make_mavlink_transport(const MavlinkEndpoint& endpoint);

}   // namespace spectra::px4

namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
