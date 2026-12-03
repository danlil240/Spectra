#pragma once

// Px4Bridge — real-time telemetry connection for Spectra PX4 adapter.
//
// Connects to a PX4 autopilot via UDP (MAVLink) for real-time data inspection.
// Runs a background receive thread that accumulates telemetry into ring buffers.
// The render thread reads via thread-safe accessors.
//
// Typical usage:
//   Px4Bridge bridge;
//   bridge.init("127.0.0.1", 14540);   // SITL default
//   bridge.start();                      // launches bg receive thread
//   // ... per frame: auto data = bridge.latest("vehicle_attitude");
//   bridge.shutdown();
//
// Thread-safety:
//   The receive thread writes ring buffers; the render thread reads snapshots.
//   Protected by a shared mutex for each topic channel.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// BridgeState
// ---------------------------------------------------------------------------

enum class BridgeState
{
    Disconnected,
    Connecting,
    Connected,
    Listening,   // socket open, no valid frame yet
    Receiving,   // at least one valid frame in the last 3 s
    LinkLost,    // frames were flowing, then none for 3 s (resumes on the next frame)
    ShuttingDown,
    Stopped,
};

const char* bridge_state_name(BridgeState s);

// ---------------------------------------------------------------------------
// TelemetryField — one named numeric value from a MAVLink message.
// ---------------------------------------------------------------------------

struct TelemetryField
{
    std::string name;
    double      value{0.0};
};

// ---------------------------------------------------------------------------
// TelemetryMessage — one decoded MAVLink message with timestamp.
// ---------------------------------------------------------------------------

struct TelemetryMessage
{
    uint32_t                    msg_id{0};
    std::string                 name;   // e.g. "ATTITUDE", "GPS_RAW_INT"
    uint64_t                    timestamp_us{0};
    std::vector<TelemetryField> fields;

    // Header of the frame (filled by decode_mavlink_frame).
    uint8_t sysid{0};
    uint8_t compid{0};
    uint8_t seq{0};

    // Plot X in seconds on the bridge's session time base (filled by the
    // bridge): the message's own boot time mapped by a fixed per-source offset,
    // or receive time since the bridge started when the message has none.
    double time_s{0.0};
};

// ---------------------------------------------------------------------------
// TelemetryChannel — ring buffer for one message type.
// ---------------------------------------------------------------------------

struct TelemetryChannel
{
    std::string                   name;
    std::vector<TelemetryMessage> buffer;   // circular buffer
    size_t                        write_pos{0};
    size_t                        capacity{1000};
    size_t                        count{0};
    mutable std::mutex            mutex;

    void                          push(TelemetryMessage msg);
    std::vector<TelemetryMessage> snapshot() const;
    TelemetryMessage              latest() const;

    // Appends the messages pushed since `cursor` to `out` (oldest first) and
    // advances `cursor` to the current sequence; a cursor of 0 returns the
    // whole ring.  Messages the ring already overwrote are skipped.  Returns
    // the number appended.
    size_t read_since(uint64_t& cursor, std::vector<TelemetryMessage>& out) const;

    // Total messages ever pushed (the sequence a cursor refers to).
    uint64_t sequence() const;

    // Resizes the ring, keeping the newest messages.
    void set_capacity(size_t new_capacity);

    // Rate bookkeeping owned by Px4Bridge::tick().
    uint64_t rate_prev_count{0};
};

// ---------------------------------------------------------------------------
// decode_mavlink_frame — decode one MAVLink v1/v2 frame starting at data[0].
// ---------------------------------------------------------------------------

enum class MavlinkFrameStatus
{
    Ok,          // frame decoded into `out`
    UnknownId,   // complete frame, id not decoded (CRC not verifiable); `out` untouched
    BadCrc,      // checksum mismatch (returns 0)
    Invalid,     // not a (complete) frame (returns 0)
};

// Returns the number of bytes the frame occupies (header + payload + CRC +
// signature if present), or 0 if data does not start with a valid frame.
// For UnknownId the frame length is returned so the caller can skip it.
// Verifies the X.25 checksum with CRC_EXTRA for the decoded message ids.
size_t decode_mavlink_frame(const uint8_t*      data,
                            size_t              len,
                            TelemetryMessage&   out,
                            MavlinkFrameStatus* status = nullptr);

// ---------------------------------------------------------------------------
// Px4Bridge
// ---------------------------------------------------------------------------

class Px4Bridge
{
   public:
    Px4Bridge();
    ~Px4Bridge();

    // Non-copyable, non-movable.
    Px4Bridge(const Px4Bridge&)            = delete;
    Px4Bridge& operator=(const Px4Bridge&) = delete;
    Px4Bridge(Px4Bridge&&)                 = delete;
    Px4Bridge& operator=(Px4Bridge&&)      = delete;

    // ------------------------------------------------------------------
    // Lifecycle
    // ------------------------------------------------------------------

    // Configure the UDP endpoint for MAVLink communication.
    // Default port 14540 = PX4 SITL; 14550 = QGroundControl.
    bool init(const std::string& host = "127.0.0.1", uint16_t port = 14540);

    // Start the background receive thread.  The session time origin is taken
    // by the first start() and kept by later ones.
    bool start();

    // Stop the receive thread and close the socket.
    void shutdown();

    // ------------------------------------------------------------------
    // State
    // ------------------------------------------------------------------

    BridgeState state() const { return state_.load(std::memory_order_acquire); }
    bool        is_receiving() const { return state() == BridgeState::Receiving; }
    bool        is_connected() const
    {
        auto s = state();
        return s == BridgeState::Connected || s == BridgeState::Listening
               || s == BridgeState::Receiving || s == BridgeState::LinkLost;
    }
    bool is_link_lost() const { return state() == BridgeState::LinkLost; }

    const std::string& host() const { return host_; }
    uint16_t           port() const { return port_; }

    // ------------------------------------------------------------------
    // Data access (render thread)
    // ------------------------------------------------------------------

    // List all active telemetry channels (message types seen so far).
    std::vector<std::string> channel_names() const;

    // Get a snapshot of all messages for a channel.
    std::vector<TelemetryMessage> channel_snapshot(const std::string& name) const;

    // Get the most recent message for a channel.
    std::optional<TelemetryMessage> channel_latest(const std::string& name) const;

    // Total messages received since start.
    uint64_t total_messages() const { return total_msg_count_.load(std::memory_order_relaxed); }

    // Messages per second (computed from last 1-second window); 0 once no
    // frame has arrived for a full window.
    double message_rate() const { return msg_rate_.load(std::memory_order_relaxed); }

    // Appends the messages of a channel that arrived after `cursor` and
    // advances it (see TelemetryChannel::read_since).  0 for an unknown channel.
    size_t channel_read_since(const std::string&             name,
                              uint64_t&                      cursor,
                              std::vector<TelemetryMessage>& out) const;

    // Packet loss from the MAVLink sequence numbers, summed over all
    // (sysid, compid) sources.  Sequences wrap at 255.
    uint64_t packets_lost() const { return packets_lost_.load(std::memory_order_relaxed); }
    uint64_t frames_received() const { return frames_received_.load(std::memory_order_relaxed); }
    double   loss_percent() const;

    // How much history each channel keeps, in seconds (default 60).  A channel
    // holds max(1000, rate x window) messages, at most kMaxChannelCapacity.
    void   set_history_window(double seconds);
    double history_window() const { return history_window_s_.load(std::memory_order_relaxed); }
    static constexpr size_t kMinChannelCapacity = 1000;
    static constexpr size_t kMaxChannelCapacity = 100000;

    // Frames dropped because the checksum did not match.
    uint64_t crc_failures() const { return crc_failures_.load(std::memory_order_relaxed); }

    // Complete frames with an id we do not decode (no channel is created).
    uint64_t unknown_messages() const { return unknown_messages_.load(std::memory_order_relaxed); }

    // Scan one received datagram for MAVLink frames and store decoded messages.
    // Returns the number of valid frames found (decoded or unknown id).
    // Public so tests can feed constructed frames without a socket.
    size_t process_datagram(const uint8_t* data, size_t n);

    // ------------------------------------------------------------------
    // Time (injectable so tests need no sleeping)
    // ------------------------------------------------------------------

    // Seconds on a monotonic clock.  Default: std::chrono::steady_clock.  Set
    // before start(); resets the session origin to the new clock's "now".
    using ClockFn = std::function<double()>;
    void set_clock(ClockFn clock);

    // Per-iteration housekeeping of the receive thread: message rate, channel
    // capacity and the 3 s link-lost check.  Public so tests can drive it.
    void tick();

    // Marks the socket as open and waiting for frames.  Called by the receive
    // thread; public so tests can exercise the link logic without a socket.
    void begin_listening();

    // A new connection (called by start(); public for tests).  The first one
    // takes the time origin; later ones keep it, so time never goes backwards
    // across a reconnect and the retained histories stay valid.
    void begin_session();

    static constexpr double kLinkTimeoutS = 3.0;

    // ------------------------------------------------------------------
    // Callbacks
    // ------------------------------------------------------------------

    using StateCallback = std::function<void(BridgeState)>;
    void set_state_callback(StateCallback cb) { state_cb_ = std::move(cb); }

    // ------------------------------------------------------------------
    // Error handling
    // ------------------------------------------------------------------

    const std::string& last_error() const noexcept { return last_error_; }

   private:
    void   receive_thread_func();
    void   set_state(BridgeState s);
    double now_s() const;
    void   reset_session(bool keep_origin);
    void   track_sequence(uint8_t sysid, uint8_t compid, uint8_t seq);
    double map_time(const TelemetryMessage& msg, double now_rel);

    // Get or create a channel for a message name.
    TelemetryChannel& get_channel(const std::string& name);

    std::string host_{"127.0.0.1"};
    uint16_t    port_{14540};
    int         socket_fd_{-1};

    std::thread              recv_thread_;
    std::atomic<BridgeState> state_{BridgeState::Disconnected};
    std::atomic<bool>        stop_requested_{false};

    mutable std::mutex                                                 channels_mutex_;
    std::unordered_map<std::string, std::unique_ptr<TelemetryChannel>> channels_;

    std::atomic<uint64_t> total_msg_count_{0};
    std::atomic<double>   msg_rate_{0.0};
    std::atomic<uint64_t> crc_failures_{0};
    std::atomic<uint64_t> unknown_messages_{0};
    std::atomic<uint64_t> packets_lost_{0};
    std::atomic<uint64_t> frames_received_{0};
    std::atomic<double>   history_window_s_{60.0};

    // Time base.  clock_ is set before start(); origin_s_ is written by
    // start()/set_clock() before the receive thread exists.
    ClockFn clock_;
    double  origin_s_{0.0};
    bool    session_started_{false};

    // Written by the receive thread (process_datagram / tick) only.
    std::atomic<double> last_frame_s_{0.0};
    double              last_rate_s_{0.0};
    uint64_t            rate_prev_total_{0};

    struct SourceSeq
    {
        bool    seen{false};
        uint8_t last{0};
    };
    std::unordered_map<uint16_t, SourceSeq> sources_;

    struct TimeAnchor
    {
        double offset{0.0};
        double last_src{0.0};
    };
    std::unordered_map<uint32_t, TimeAnchor> anchors_;

    StateCallback state_cb_;
    std::string   last_error_;
};

}   // namespace spectra::adapters::px4
